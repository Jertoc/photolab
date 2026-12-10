# Writes buildinfo.h with the commit this build came from. CMakeLists.txt runs
# it on every build; configure_file leaves the header untouched when the commit
# is unchanged, so an unchanged tree rebuilds nothing.
set(commit unknown)
find_package(Git QUIET)
if(GIT_FOUND)
  execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${SOURCE_DIR}" rev-parse --short=12 HEAD
                  OUTPUT_VARIABLE head RESULT_VARIABLE failed
                  OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  if(NOT failed AND head)
    set(commit "${head}")
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${SOURCE_DIR}" status --porcelain --untracked-files=no
                    OUTPUT_VARIABLE changes RESULT_VARIABLE failed ERROR_QUIET)
    if(failed OR changes)
      string(APPEND commit "-dirty")
    endif()
  endif()
endif()
file(WRITE "${OUTPUT}.in" "#pragma once\n#define PHOTOLAB_COMMIT \"@commit@\"\n")
configure_file("${OUTPUT}.in" "${OUTPUT}" @ONLY)
