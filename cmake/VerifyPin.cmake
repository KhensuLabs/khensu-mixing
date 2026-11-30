# SHIP-5: a fetched dependency must be the commit we reviewed, not whatever
# its tag points at today. The Fetch*.cmake files keep fetching by tag (a
# shallow clone needs a ref name) and then call this, which fails configure
# when the checkout is any other commit - a moved or re-pushed tag stops the
# build instead of compiling unreviewed code.
#
#   khensu_verify_pin(<name> <source dir> <full commit sha>)
#
# A source supplied with FETCHCONTENT_SOURCE_DIR_<NAME> that is not a git
# checkout only warns in a development configure: that is a deliberate local
# override. In a release configure (-DKHENSU_RELEASE=ON, which
# scripts/build_release.ps1 passes) every case where the pin cannot be checked
# - git missing, the source not a checkout, rev-parse failing - is an error
# (LOW-27): a release machine must not build whatever happens to be in _deps.
option(KHENSU_RELEASE "Release configure: unverifiable dependency pins are errors (LOW-27)" OFF)

function(_khensu_pin_unverified message_text)
    if(KHENSU_RELEASE)
        message(FATAL_ERROR "${message_text} - a release configure (KHENSU_RELEASE=ON) requires every "
                            "pin to be verified. Put git on PATH and let FetchContent clone the source.")
    else()
        message(WARNING "${message_text}")
    endif()
endfunction()

function(khensu_verify_pin name source_dir expected_sha)
    find_package(Git QUIET)
    if(NOT GIT_FOUND)
        _khensu_pin_unverified("${name}: cannot verify the pinned commit ${expected_sha} (git not found)")
        return()
    endif()
    if(NOT EXISTS "${source_dir}/.git")
        _khensu_pin_unverified("${name}: cannot verify the pinned commit ${expected_sha} (no git checkout at ${source_dir})")
        return()
    endif()
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${source_dir}" rev-parse HEAD
        OUTPUT_VARIABLE _khensu_head
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE _khensu_rc
        ERROR_QUIET)
    if(NOT _khensu_rc EQUAL 0)
        _khensu_pin_unverified("${name}: git rev-parse failed in ${source_dir}; pin not verified")
        return()
    endif()
    if(NOT _khensu_head STREQUAL expected_sha)
        message(FATAL_ERROR "${name}: ${source_dir} is at ${_khensu_head}, but the reviewed pin is "
                            "${expected_sha}. The tag moved or the checkout is stale. Review the "
                            "change and update the pin in cmake/, or delete the source directory "
                            "and configure again.")
    endif()
endfunction()
