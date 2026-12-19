[CmdletBinding()]
param(
    [string]$ZigPath = 'zig.exe',
    [string]$OutputDirectory = (Join-Path $PSScriptRoot 'dist')
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# Use the headers from the same Windows x64 Zig distribution as the compiler.
$zig = (Get-Command -Name $ZigPath -CommandType Application -ErrorAction Stop |
    Select-Object -First 1).Source
$headers = Join-Path (Split-Path -Parent $zig) 'lib\libc\include'
if (-not (Test-Path -LiteralPath (Join-Path $headers 'any-windows-any\windows.h'))) {
    throw 'Set -ZigPath to the zig.exe in the unpacked Zig distribution.'
}

$outputPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
$output = [IO.Directory]::CreateDirectory($outputPath)
$exe = Join-Path $output.FullName 'MemoryCleanup.exe'
$resource = Join-Path $output.FullName ([IO.Path]::GetRandomFileName() + '.res')

Push-Location -LiteralPath (Join-Path $PSScriptRoot 'resources')
try {
    & $zig rc /fo $resource MemoryCleanup.rc
    if ($LASTEXITCODE -ne 0) { throw "Resource compilation failed ($LASTEXITCODE)." }

    Set-Location -LiteralPath (Join-Path $PSScriptRoot 'src')
    $flags = @(
        '-target', 'x86_64-windows-gnu', '-D_WIN32_WINNT=0x0A00', '-DUNICODE', '-D_UNICODE',
        '-Oz', '-flto', '-s', '-Wall', '-Wextra', '-Werror', '-Wno-cast-function-type-mismatch',
        '-nostdlib',
        '-isystem', (Join-Path $headers 'any-windows-any'),
        '-isystem', (Join-Path $headers 'x86_64-windows-gnu'),
        '-Wl,-e,entry', '-Wl,--subsystem,windows'
    )
    $inputs = @('main.c', 'ui.c', 'backend.c', 'policy.c', $resource)
    $libraries = @('-lkernel32', '-luser32', '-ladvapi32', '-lshell32', '-lgdi32', '-ldwmapi')
    & $zig cc @flags @inputs @libraries -o $exe
    if ($LASTEXITCODE -ne 0) { throw "Compilation failed ($LASTEXITCODE)." }
    Get-Item -LiteralPath $exe
}
finally {
    Pop-Location
    if (Test-Path -LiteralPath $resource) { Remove-Item -LiteralPath $resource }
}
