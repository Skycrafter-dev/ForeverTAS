# The Windows offscreen Qt plugin does not discover installed fonts as the windows
# plugin does. With no font directory, it draws square placeholders and measures
# every glyph at one full em, producing false layout failures in headless CI.
if(NOT CMAKE_HOST_WIN32 OR NOT WIN32 OR NOT IS_DIRECTORY "$ENV{SystemRoot}/Fonts")
    return()
endif()
file(TO_CMAKE_PATH "$ENV{SystemRoot}/Fonts" _ft_test_fontdir)
get_property(_ft_tests DIRECTORY PROPERTY TESTS)
foreach(_ft_test IN LISTS _ft_tests)
    get_property(_ft_env TEST "${_ft_test}" PROPERTY ENVIRONMENT)
    if("QT_QPA_PLATFORM=offscreen" IN_LIST _ft_env)
        set_property(TEST "${_ft_test}" APPEND PROPERTY ENVIRONMENT
            "QT_QPA_FONTDIR=${_ft_test_fontdir}")
    endif()
endforeach()
unset(_ft_test)
unset(_ft_tests)
unset(_ft_env)
unset(_ft_test_fontdir)
