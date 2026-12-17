# Use only a newly created and mounted scratch VHD/VHDX labelled KOSVFAT.
# Never creates, mounts, formats, or converts a disk.
[CmdletBinding(SupportsShouldProcess)]
param(
    [Parameter(Mandatory)][string]$VhdPath,
    [switch]$VerifyOnly
)
$ErrorActionPreference = 'Stop'
$file = Get-Item -LiteralPath $VhdPath
if ($file.PSIsContainer -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
    $file.Name -notmatch '(?i)^kos-vfat-fixture-[a-z0-9_-]+\.vhdx?$') {
    throw 'Expected a separate kos-vfat-fixture-*.vhd or .vhdx file.'
}
$image = Get-DiskImage -ImagePath $file.FullName
if (-not $image.Attached) { throw 'Mount the scratch VHD first.' }
$disks = @($image | Get-Disk)
if ($disks.Count -ne 1 -or $disks[0].IsBoot -or $disks[0].IsSystem -or
    $disks[0].BusType -ne 'File Backed Virtual' -or
    (-not $VerifyOnly -and $disks[0].IsReadOnly)) {
    throw 'Expected a single, non-system, file-backed virtual disk.'
}
$volumes = @($disks[0] | Get-Partition | Get-Volume)
if ($volumes.Count -ne 1 -or $volumes[0].FileSystem -ne 'FAT32' -or
    $volumes[0].FileSystemLabel -ne 'KOSVFAT' -or -not $volumes[0].DriveLetter) {
    throw 'Expected one mounted FAT32 volume labelled KOSVFAT with a drive letter.'
}
$root = '{0}:\' -f $volumes[0].DriveLetter
$target = Join-Path $root 'HOME\EXAMPLES'
$fixture = Join-Path $PSScriptRoot 'fixtures\vfat'
$files = @(Get-ChildItem -LiteralPath $fixture -File -Recurse)
if (-not $VerifyOnly) {
    if (Test-Path -LiteralPath (Join-Path $root 'HOME')) {
        throw 'The scratch volume is not fresh (HOME already exists). Use -VerifyOnly to validate it.'
    }
    if (-not $PSCmdlet.ShouldProcess($file.FullName, 'Copy VFAT fixture files without overwriting')) { return }
    foreach ($item in $files) {
        $relative = $item.FullName.Substring($fixture.Length + 1)
        $dest = Join-Path $target $relative
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($dest))
        [IO.File]::Copy($item.FullName, $dest, $false)
    }
}
foreach ($item in $files) {
    $relative = $item.FullName.Substring($fixture.Length + 1)
    $dest = Join-Path $target $relative
    $expected = (Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash
    $actual = (Get-FileHash -LiteralPath $dest -Algorithm SHA256).Hash
    if ($expected -ne $actual) { throw "Fixture contents differ: $relative" }
    "$actual  $relative"
}
