param(
    [switch]$Cli,
    [switch]$Test
)

$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    $src = @('src/main.cpp', 'src/usb_audio.cpp', 'src/wasapi_capture.cpp', 'src/ui.cpp')
    $libs = @('-Wl,-Bstatic', '-lpthread', '-Wl,-Bdynamic', '-lsetupapi', '-lole32', '-luuid', '-lavrt', '-lshell32', '-lgdi32')

    if ($Cli -or $Test) {
        g++ -O2 -Wall -Wextra -std=c++17 -static-libgcc -static-libstdc++ @src @libs -o AppleEarPodsBridgeCli.exe
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        if ($Test) {
            & .\AppleEarPodsBridgeCli.exe --self-test
            exit $LASTEXITCODE
        }
    } else {
        windres -I assets assets/app.rc -O coff -o app.res
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        g++ -O2 -Wall -Wextra -std=c++17 -mwindows -static-libgcc -static-libstdc++ @src app.res @libs -o AppleEarPodsBridge.exe
        $ec = $LASTEXITCODE
        Remove-Item app.res -ErrorAction SilentlyContinue
        exit $ec
    }
} finally {
    Pop-Location
}
