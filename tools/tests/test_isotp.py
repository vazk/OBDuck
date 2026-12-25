"""ISO-TP reassembly from captured frames (tools/obduck_schema/isotp.py)."""

import unittest

import support  # noqa: F401  (puts tools/ on sys.path)

from obduck_schema import candump, isotp


def frame(t_us, frame_id, data_hex):
    return candump.Frame(t_us, "can0", frame_id, False, bytes.fromhex(data_hex))


class SingleFrameTests(unittest.TestCase):
    def test_a_single_frame_strips_its_padding(self):
        result = isotp.reassemble([frame(10, 0x7E0, "02010C0000000000")])
        self.assertEqual(len(result.messages), 1)
        message = result.messages[0]
        self.assertEqual(message.payload, bytes.fromhex("010C"))
        self.assertEqual(message.frame_count, 1)
        self.assertFalse(message.multi_frame)
        self.assertEqual((message.t_first_us, message.t_last_us), (10, 10))

    def test_a_zero_or_oversized_single_frame_is_an_anomaly(self):
        result = isotp.reassemble([frame(1, 0x7E8, "0000000000000000"), frame(2, 0x7E8, "08AABBCCDDEEFF11")])
        self.assertEqual(result.messages, [])
        self.assertEqual(len(result.anomalies), 2)


class MultiFrameTests(unittest.TestCase):
    def test_first_and_consecutive_frames_rebuild_the_payload(self):
        # A 12-byte SSM read of three addresses: A8 00 00000E 00000F 000008 000015.
        frames = [
            frame(100, 0x7E0, "100EA80000000E00"),
            frame(110, 0x7E8, "300000AAAAAAAAAA"),
            frame(120, 0x7E0, "21000F0000080000"),
            frame(130, 0x7E0, "2215AAAAAAAAAAAA"),
        ]
        result = isotp.reassemble(frames)
        self.assertEqual(result.anomalies, [])
        self.assertEqual(len(result.messages), 1)
        message = result.messages[0]
        self.assertEqual(message.payload.hex().upper(), "A80000000E00000F000008000015")
        self.assertTrue(message.multi_frame)
        self.assertEqual(message.frame_count, 3)
        self.assertEqual((message.t_first_us, message.t_last_us), (100, 130))
        self.assertEqual(len(result.flow_controls), 1)
        flow = result.flow_controls[0]
        self.assertEqual((flow.frame_id, flow.status_name, flow.block_size, flow.st_min), (0x7E8, "CTS", 0, 0))

    def test_a_105_byte_init_response_spans_sixteen_frames_with_a_wrapping_sequence(self):
        payload = bytes([0xEA, 0xA2, 0x10, 0x11, 0x8F, 0x12, 0x78, 0x30, 0x07]) + bytes(range(96))
        self.assertEqual(len(payload), 105)
        frames = [frame(0, 0x7E8, "1069" + payload[:6].hex())]
        offset = 6
        sequence = 1
        t_us = 10
        while offset < len(payload):
            chunk = payload[offset : offset + 7]
            frames.append(frame(t_us, 0x7E8, "2{0:X}".format(sequence) + chunk.hex().ljust(14, "0")))
            offset += 7
            sequence = (sequence + 1) & 0x0F
            t_us += 10
        result = isotp.reassemble(frames)
        self.assertEqual(result.anomalies, [])
        self.assertEqual(len(result.messages), 1)
        self.assertEqual(result.messages[0].payload, payload)
        self.assertEqual(result.messages[0].frame_count, 16)

    def test_a_wrong_sequence_number_abandons_the_message(self):
        frames = [frame(0, 0x7E8, "1010EA0102030405"), frame(5, 0x7E8, "2306070809000000")]
        result = isotp.reassemble(frames)
        self.assertEqual(result.messages, [])
        self.assertEqual(len(result.anomalies), 1)
        self.assertIn("sequence 3 where 1 was expected", result.anomalies[0].reason)

    def test_a_consecutive_frame_without_a_first_frame_is_reported(self):
        result = isotp.reassemble([frame(0, 0x7E8, "2106070809000000")])
        self.assertEqual(result.messages, [])
        self.assertIn("no first frame", result.anomalies[0].reason)

    def test_an_unfinished_message_at_the_end_is_reported(self):
        result = isotp.reassemble([frame(0, 0x7E8, "1010EA0102030405")])
        self.assertEqual(result.messages, [])
        self.assertIn("capture ended with 6 of 16 bytes", result.anomalies[0].reason)

    def test_ids_interleave_without_mixing(self):
        frames = [
            frame(0, 0x7E0, "1008A80000000E00"),
            frame(1, 0x7E8, "1010EA0102030405"),
            frame(2, 0x7E8, "2106070809000000"),
            frame(3, 0x7E0, "21000F0000000000"),
            frame(4, 0x7E8, "22000000000000"),
        ]
        result = isotp.reassemble(frames)
        payloads = sorted((message.frame_id, message.payload.hex().upper()) for message in result.messages)
        self.assertEqual(
            payloads,
            [(0x7E0, "A80000000E00000F"), (0x7E8, "EA010203040506070809000000000000")],
        )


class FilterTests(unittest.TestCase):
    def test_only_the_requested_ids_are_reassembled(self):
        frames = [frame(0, 0x140, "0102030405060708"), frame(1, 0x7E0, "02010C0000000000")]
        result = isotp.reassemble(frames, frame_ids={0x7E0})
        self.assertEqual([message.frame_id for message in result.messages], [0x7E0])
        self.assertEqual(result.anomalies, [])


if __name__ == "__main__":
    unittest.main()
