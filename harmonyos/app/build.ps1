param([string]$DevEco = $env:DEVECO_STUDIO_HOME)

$ErrorActionPreference = 'Stop'
$revision = 'c23c137bd26ce065db923d22d9d3712103fc5c77'

if ([string]::IsNullOrWhiteSpace($DevEco) -or !(Test-Path -LiteralPath $DevEco)) {
    throw 'Set DEVECO_STUDIO_HOME or pass -DevEco <path-to-DevEco-Studio>.'
}

Push-Location $PSScriptRoot
try {
    $root = Split-Path $PSScriptRoot
    $cache = Join-Path $root '.cache'
    $libs = Join-Path $root 'build\ohos\arm64-v8a'
    $repo = Split-Path $root

    foreach ($req in @(
        (Join-Path $cache "SDL\$revision.ok"),
        (Join-Path $libs 'zstd-1.5.7\lib\libzstd.a'),
        (Join-Path $libs 'ffmpeg-9.0.2\lib\libavformat.a'),
        (Join-Path $libs 'ffmpeg-9.0.2\lib\libavcodec.a'),
        (Join-Path $libs 'ffmpeg-9.0.2\lib\libavutil.a'),
        (Join-Path $libs 'shaderc-2026.4\lib\libshaderc_combined.a')
    )) {
        if (!(Test-Path -LiteralPath $req)) {
            throw "Missing prerequisite: $req"
        }
    }

    $rawfile = Join-Path $PSScriptRoot 'entry\src\main\resources\rawfile'
    $licensesDst = Join-Path $rawfile 'licenses'
    New-Item -ItemType Directory -Force -Path $rawfile, $licensesDst | Out-Null
    Copy-Item -Force (Join-Path $repo 'extras\pipelines.list') (Join-Path $rawfile 'pipelines.list')
    Copy-Item -Force (Join-Path $repo 'extras\mhgurecomp-cjk.otf') (Join-Path $rawfile 'mhgurecomp-cjk.otf')
    Copy-Item -Force (Join-Path $repo 'LICENSE') (Join-Path $licensesDst 'LICENSE')
    Copy-Item -Force (Join-Path $repo 'THIRD_PARTY_NOTICES') (Join-Path $licensesDst 'THIRD_PARTY_NOTICES')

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

    hvigorw.bat --mode module -p module=entry@default -p product=default assembleHap --no-daemon
    if ($LASTEXITCODE -ne 0) { throw 'assembleHap failed' }

    $out = 'entry/build/default/outputs/default'
    python -I -B verify_hap.py "$out/entry-default-unsigned.hap"
    if ($LASTEXITCODE -ne 0) { throw 'Unsigned HAP check failed' }
    if (Test-Path -LiteralPath "$out/entry-default-signed.hap") {
        python -I -B verify_hap.py "$out/entry-default-signed.hap"
        if ($LASTEXITCODE -ne 0) { throw 'Signed HAP check failed' }
    }
} finally {
    Pop-Location
}
