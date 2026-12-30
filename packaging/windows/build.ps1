param(
    [ValidateSet('x64', 'arm64')][string]$Arch = 'x64',
    [string]$Version
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
if (-not $Version) { $Version = (Select-String -Path (Join-Path $root 'src/wire.blood') -Pattern 'VERSION: str = "(.+)"').Matches[0].Groups[1].Value }
$build = Join-Path $root "build/windows-$Arch"
$app = Join-Path $root 'dist/infinitZoom'
$loaderVersion = '1.0.4443.33'
$loaderSum = 'a570cb0767db31c525040c4f889aa32cedbd71ff92d5fc2e0e98b85f9530d44b'

function Get-Loader {
    $package = Join-Path $build "webview2-$loaderVersion.zip"
    if (-not (Test-Path $package)) {
        Invoke-WebRequest -UseBasicParsing "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/$loaderVersion" -OutFile $package
    }
    $sum = (Get-FileHash $package -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($sum -ne $loaderSum) {
        Remove-Item $package
        throw "The WebView2 package has the wrong checksum: $sum"
    }
    $folder = Join-Path $build "webview2-$loaderVersion"
    if (-not (Test-Path $folder)) { Expand-Archive $package $folder }
    return $folder
}

function New-Icon([string]$picture) {
    Add-Type -AssemblyName System.Drawing
    $source = [System.Drawing.Image]::FromFile($picture)
    try {
        foreach ($size in 16, 24, 32, 48, 64, 128, 256) {
            $small = New-Object System.Drawing.Bitmap $size, $size
            $pen = [System.Drawing.Graphics]::FromImage($small)
            $pen.InterpolationMode = 'HighQualityBicubic'
            $pen.DrawImage($source, 0, 0, $size, $size)
            $pen.Dispose()
            $bytes = New-Object System.IO.MemoryStream
            $small.Save($bytes, [System.Drawing.Imaging.ImageFormat]::Png)
            $small.Dispose()
            [pscustomobject]@{ Size = $size; Bytes = $bytes.ToArray() }
        }
    } finally {
        $source.Dispose()
    }
}

function New-IconIndex($pictures, [bool]$forFile) {
    $stream = New-Object System.IO.MemoryStream
    $writer = New-Object System.IO.BinaryWriter $stream
    $writer.Write([uint16]0)
    $writer.Write([uint16]1)
    $writer.Write([uint16]$pictures.Count)
    $offset = 6 + 16 * $pictures.Count
    $number = 1
    foreach ($picture in $pictures) {
        $side = [byte]($picture.Size % 256)
        $writer.Write($side)
        $writer.Write($side)
        $writer.Write([uint16]0)
        $writer.Write([uint16]1)
        $writer.Write([uint16]32)
        $writer.Write([uint32]$picture.Bytes.Length)
        if ($forFile) { $writer.Write([uint32]$offset) } else { $writer.Write([uint16]$number) }
        $offset += $picture.Bytes.Length
        $number++
    }
    if ($forFile) { foreach ($picture in $pictures) { $writer.Write([byte[]]$picture.Bytes) } }
    $writer.Flush()
    return , $stream.ToArray()
}

function Add-Resources([string]$program, $pictures) {
    Add-Type -Namespace InfinitZoom -Name Resources -MemberDefinition @'
[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern IntPtr BeginUpdateResourceW(string file, bool clear);
[DllImport("kernel32.dll", SetLastError = true)]
public static extern bool UpdateResourceW(IntPtr update, IntPtr kind, IntPtr name, ushort language, byte[] bytes, uint length);
[DllImport("kernel32.dll", SetLastError = true)]
public static extern bool EndUpdateResourceW(IntPtr update, bool discard);
'@
    $manifest = [System.Text.Encoding]::UTF8.GetBytes([System.IO.File]::ReadAllText((Join-Path $PSScriptRoot 'infinitZoom.manifest')).Replace('0.0.0.0', "$Version.0"))
    $index = New-IconIndex $pictures $false
    $update = [InfinitZoom.Resources]::BeginUpdateResourceW($program, $false)
    if ($update -eq [IntPtr]::Zero) { throw "Couldn't open $program to add its icon." }
    $done = [InfinitZoom.Resources]::UpdateResourceW($update, [IntPtr]24, [IntPtr]1, 1033, $manifest, $manifest.Length)
    $done = [InfinitZoom.Resources]::UpdateResourceW($update, [IntPtr]14, [IntPtr]1, 1033, $index, $index.Length) -and $done
    $number = 1
    foreach ($picture in $pictures) {
        $done = [InfinitZoom.Resources]::UpdateResourceW($update, [IntPtr]3, [IntPtr]$number, 1033, $picture.Bytes, $picture.Bytes.Length) -and $done
        $number++
    }
    if (-not ([InfinitZoom.Resources]::EndUpdateResourceW($update, -not $done) -and $done)) { throw "Couldn't add the icon to $program." }
}

function Set-Windowed([string]$program) {
    $bytes = [System.IO.File]::ReadAllBytes($program)
    $header = [System.BitConverter]::ToInt32($bytes, 0x3C)
    if ([System.BitConverter]::ToUInt32($bytes, $header) -ne 0x4550) { throw "$program isn't a Windows program." }
    $bytes[$header + 0x5C] = 2
    $bytes[$header + 0x5D] = 0
    [System.IO.File]::WriteAllBytes($program, $bytes)
}

# Without this Blood targets recent processors, and the app crashes at startup on
# PCs from before about 2013.
if (-not $env:BLOOD_CPU) { $env:BLOOD_CPU = 'generic' }

# Blood needs clang. Use the one Visual Studio ships when none is on PATH.
if (-not $env:BLOOD_CC -and -not (Get-Command clang.exe -ErrorAction SilentlyContinue)) {
    $where = "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe"
    if (Test-Path $where) {
        $clang = & $where -latest -products * -find 'VC/Tools/Llvm/x64/bin/clang.exe' | Select-Object -First 1
        if ($clang) { $env:BLOOD_CC = $clang }
    }
}

New-Item -ItemType Directory -Force $build | Out-Null
$loader = Get-Loader
Push-Location $root
try {
    & blood build infinitzoom.main --release --target "windows-$Arch" -o "$build/infinitZoom.exe"
    if ($LASTEXITCODE -ne 0) { throw 'The build failed.' }
} finally {
    Pop-Location
}

if (Test-Path $app) { Remove-Item -Recurse -Force $app }
New-Item -ItemType Directory -Force "$app/fonts", "$app/licenses", "$app/terminal" | Out-Null
$pictures = @(New-Icon (Join-Path $root 'assets/icon/icon.png'))
[System.IO.File]::WriteAllBytes("$build/infinitZoom.ico", (New-IconIndex $pictures $true))
Copy-Item "$build/infinitZoom.exe" "$app/infinitZoom.exe"
Add-Resources "$app/infinitZoom.exe" $pictures
Copy-Item "$app/infinitZoom.exe" "$app/infinitZoom.com"
Set-Windowed "$app/infinitZoom.exe"
Copy-Item "$root/assets/fonts/*" "$app/fonts/"
Copy-Item "$root/assets/terminal/*" "$app/terminal/"
Copy-Item "$root/assets/licenses/*" "$app/licenses/"
Copy-Item "$loader/build/native/$Arch/WebView2Loader.dll" $app
Copy-Item "$loader/LICENSE.txt" "$app/licenses/WebView2.txt"

$zip = Join-Path $root "dist/infinitZoom-$Version-windows-$Arch.zip"
Compress-Archive -Path $app -DestinationPath $zip -Force
Write-Output $zip

$maker = Get-Command ISCC.exe -ErrorAction SilentlyContinue
if ($maker) {
    & $maker.Source /Qp "/DAppVersion=$Version" "/DAppArch=$Arch" "$PSScriptRoot/infinitZoom.iss"
    if ($LASTEXITCODE -ne 0) { throw 'The installer could not be made.' }
    Write-Output (Join-Path $root "dist/infinitZoom-$Version-windows-$Arch-setup.exe")
}
