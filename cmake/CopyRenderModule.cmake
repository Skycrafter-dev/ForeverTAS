# cmake -DFROM=<module build output> -DTO=<the app's folder> -P CopyRenderModule.cmake
# Puts the In-game render module and its libraries (not their licenses) beside
# the app in the build tree.
file(GLOB files LIST_DIRECTORIES false "${FROM}/*")
if(NOT files)
    message(FATAL_ERROR "no render module in ${FROM}")
endif()
file(MAKE_DIRECTORY "${TO}")
file(COPY ${files} DESTINATION "${TO}")
