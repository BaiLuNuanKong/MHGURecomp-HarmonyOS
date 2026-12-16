param([string]$DevEco = $env:DEVECO_STUDIO_HOME)

$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($DevEco) -or !(Test-Path -LiteralPath $DevEco)) {
    throw 'DevEco Studio path not found. Pass -DevEco <path> or set $env:DEVECO_STUDIO_HOME.'
}
$revision = 'c23c137bd26ce065db923d22d9d3712103fc5c77'
Push-Location $PSScriptRoot
try {
    $cache = Join-Path $PSScriptRoot '.cache'
    $env:DEVECO_SDK_HOME = "$DevEco\sdk"
    $env:JAVA_HOME = "$DevEco\jbr"
    $env:Path = "$DevEco\tools\node;$DevEco\tools\ohpm\bin;$DevEco\tools\hvigor\bin;$env:JAVA_HOME\bin;$env:Path"
    $env:HVIGOR_USER_HOME = "$cache\hvigor"
    $env:TEMP = "$cache\temp"
    $env:TMP = $env:TEMP
    New-Item -ItemType Directory -Force -Path $env:TEMP | Out-Null

    if (!(Test-Path -LiteralPath 'build-profile.json5')) {
        Copy-Item -LiteralPath 'build-profile.template.json5' -Destination 'build-profile.json5'
    }
    if (!(Test-Path -LiteralPath "$cache\SDL\$revision.ok")) {
        $sdlGit = "$cache\sdl-git"
        if (!(Test-Path -LiteralPath "$sdlGit\HEAD")) {
            git init --bare $sdlGit
            if ($LASTEXITCODE -ne 0) { throw 'SDL git init failed' }
        }
        git -C $sdlGit cat-file -e "$revision^{commit}" 2>$null
        if ($LASTEXITCODE -ne 0) {
            git -C $sdlGit fetch --no-tags --no-recurse-submodules --depth=1 https://github.com/libsdl-org/SDL.git $revision
            if ($LASTEXITCODE -ne 0) { throw 'SDL fetch failed' }
        }
        New-Item -ItemType Directory -Force -Path "$cache\SDL" | Out-Null
        git -C $sdlGit archive --format=tar "--output=$cache\sdl.tar" $revision CMakeLists.txt cmake include src LICENSE.txt
        if ($LASTEXITCODE -ne 0) { throw 'SDL archive failed' }
        tar -xf "$cache\sdl.tar" -C "$cache\SDL"
        if ($LASTEXITCODE -ne 0) { throw 'SDL extraction failed' }
        New-Item -ItemType File -Path "$cache\SDL\$revision.ok" | Out-Null
    }
    hvigorw.bat --mode module -p module=entry@default -p product=default assembleHap --no-daemon
    if ($LASTEXITCODE -ne 0) { throw 'assembleHap failed' }
    $out = 'entry/build/default/outputs/default'
    python -B verify_hap.py "$out/entry-default-unsigned.hap"
    if ($LASTEXITCODE -ne 0) { throw 'Unsigned HAP check failed' }
    if (Test-Path -LiteralPath "$out/entry-default-signed.hap") {
        python -B verify_hap.py "$out/entry-default-signed.hap"
        if ($LASTEXITCODE -ne 0) { throw 'Signed HAP check failed' }
    }
} finally {
    Pop-Location
}
