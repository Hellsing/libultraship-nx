# Applies a dependency source patch or verifies that it is already applied.
# In variables: patch_file, normalized_patch_file, Python3_EXECUTABLE, normalize_patch_script
#
# Safety properties:
#   * never runs `git reset --hard` or discards working-tree changes;
#   * fails closed with the working-tree status when the patch applies in
#     neither direction;
#   * writes an LF-normalized build-owned copy of the patch bytes before
#     applying, so applied additions do not carry CR bytes on Windows;
#   * tolerates CR/LF differences in an already-materialized target worktree
#     via --ignore-whitespace, and verifies the applied result with the
#     reverse check;
#   * is idempotent when the canonical patch was already applied.

if(NOT DEFINED patch_file OR NOT EXISTS "${patch_file}")
    message(FATAL_ERROR "git-patch.cmake: patch_file does not exist: '${patch_file}'")
endif()
if(NOT DEFINED normalized_patch_file OR normalized_patch_file STREQUAL "" OR
   NOT DEFINED Python3_EXECUTABLE OR NOT DEFINED normalize_patch_script)
    message(FATAL_ERROR "git-patch.cmake: missing normalized_patch_file/Python3_EXECUTABLE/normalize_patch_script")
endif()

execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${normalize_patch_script}" "${patch_file}" "${normalized_patch_file}"
    RESULT_VARIABLE norm_rc
    ERROR_VARIABLE norm_err
    OUTPUT_QUIET
)
if(NOT norm_rc EQUAL 0)
    message(FATAL_ERROR "git-patch.cmake: failed to normalize ${patch_file}:\n${norm_err}")
endif()
set(apply_patch "${normalized_patch_file}")

execute_process(
    COMMAND git -c core.autocrlf=false -c core.eol=lf apply --reverse --check --ignore-whitespace "${apply_patch}"
    RESULT_VARIABLE reverse_rc
    OUTPUT_QUIET
    ERROR_QUIET
)
if(reverse_rc EQUAL 0)
    message(STATUS "Patch already applied: ${patch_file}")
    return()
endif()

execute_process(
    COMMAND git -c core.autocrlf=false -c core.eol=lf apply --check --ignore-whitespace "${apply_patch}"
    RESULT_VARIABLE check_rc
    ERROR_VARIABLE check_err
    OUTPUT_QUIET
)
if(NOT check_rc EQUAL 0)
    execute_process(
        COMMAND git status --porcelain
        OUTPUT_VARIABLE status_out
        ERROR_QUIET
    )
    message(FATAL_ERROR
        "Failed to apply ${patch_file} in the current checkout; refusing to reset or discard worktree changes.\n"
        "Checkout status:\n${status_out}\n"
        "git apply --check error:\n${check_err}")
endif()

execute_process(
    COMMAND git -c core.autocrlf=false -c core.eol=lf apply --ignore-whitespace "${apply_patch}"
    RESULT_VARIABLE apply_rc
    ERROR_VARIABLE apply_err
    OUTPUT_QUIET
)
if(NOT apply_rc EQUAL 0)
    message(FATAL_ERROR "Failed to apply ${patch_file}:\n${apply_err}")
endif()

execute_process(
    COMMAND git -c core.autocrlf=false -c core.eol=lf apply --reverse --check --ignore-whitespace "${apply_patch}"
    RESULT_VARIABLE verify_rc
    ERROR_QUIET
    OUTPUT_QUIET
)
if(NOT verify_rc EQUAL 0)
    message(FATAL_ERROR "Patch verification failed after applying ${patch_file}")
endif()
message(STATUS "Successfully patched with ${patch_file}")
