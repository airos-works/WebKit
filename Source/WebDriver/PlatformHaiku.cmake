# The Haiku port's driver talks to the browser through the socket remote
# inspector (USE_INSPECTOR_SOCKET_SERVER), as the Windows and PlayStation
# ports do, and starts the browser itself when no target is given.
set(WebDriver_OUTPUT_NAME WebKitWebDriver)

list(APPEND WebDriver_SOURCES
    haiku/WebDriverServiceHaiku.cpp

    socket/CapabilitiesSocket.cpp
    socket/HTTPParser.cpp
    socket/HTTPServerSocket.cpp
    socket/SessionHostSocket.cpp

    unix/LoggingUnix.cpp
)

list(APPEND WebDriver_PRIVATE_INCLUDE_DIRECTORIES
    "${WEBDRIVER_DIR}/socket"
)

list(APPEND WebDriver_FRAMEWORKS
    JavaScriptCore
)

# BMessenger: asking a browser the driver started to quit.
list(APPEND WebDriver_LIBRARIES
    be
    network
)
