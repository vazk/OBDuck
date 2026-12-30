# Component: join_proof - the V1 join proof (D-097, docs/14-wire-format.md § "V1 join proof -
# frozen"): the JOIN_PROOF, JOIN_ACCEPTED and PEER_CONFIRMED bodies and their tags, A's and B's
# verifier, and C's prover. The keys come from pair_keys's frozen join_proof(sender, receiver).
#
# nanopb is a PUBLIC dependency: a refusal is the generated CommandResult's status and detail.
# The component carries JOIN bodies, not the ctl session that carries them, so its runner, the
# firmware runner for vector class 16, drives it directly.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/join_proof.cpp"
        INCLUDE_DIRS "include"
        REQUIRES crypto pair_keys nanopb
    )
    return()
endif()

obduck_host_library(obduck_join_proof src/join_proof.cpp)
target_link_libraries(obduck_join_proof PUBLIC obduck_crypto obduck_pair_keys obduck_nanopb)

obduck_add_host_test(join_proof_vector_test
    SOURCES test/join_proof_vector_test.cpp
    LIBRARIES obduck_join_proof obduck_vectors
)
