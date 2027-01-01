<#
Packs proj.db, proj.ini, and gdal-data/* into a single raw-deflate bundle
(runtime_bundle.bin) for embedding as an RCDATA resource in a standalone
static Lazuli.exe.

Format:
  [8 bytes]  ASCII magic "LPRUN001"
  [8 bytes]  uint64 little-endian uncompressed payload size
  [8 bytes]  uint64 little-endian compressed payload size
  [8 bytes]  uint64 little-endian FNV-1a hash of compressed payload
  [N bytes]  raw deflate stream containing:
               uint32 fileCount
               repeated fileCount times:
                 uint32 relPathByteLen
                 UTF-8 relPath (forward slashes, e.g. "proj.db", "gdal-data/pcs.csv")
                 uint64 fileByteLen
                 raw file bytes
#>
param(
    [Parameter(Mandatory=$true)][string]$VcpkgShareDir,
    [Parameter(Mandatory=$true)][string]$OutputFile
)

$ErrorActionPreference = "Stop"

# 1. Collect files to pack
$entries = New-Object System.Collections.Generic.List[object]

$projDb = Join-Path $VcpkgShareDir "proj\proj.db"
$projIni = Join-Path $VcpkgShareDir "proj\proj.ini"
$gdalDir = Join-Path $VcpkgShareDir "gdal"

if (-not (Test-Path $projDb))  { throw "Missing proj.db at $projDb" }
if (-not (Test-Path $projIni)) { throw "Missing proj.ini at $projIni" }
if (-not (Test-Path $gdalDir)) { throw "Missing gdal data dir at $gdalDir" }

$entries.Add([PSCustomObject]@{ Rel = "proj.db";  Full = $projDb })
$entries.Add([PSCustomObject]@{ Rel = "proj.ini"; Full = $projIni })

$gdalRoot = (Resolve-Path $gdalDir).Path
Get-ChildItem $gdalRoot -File -Recurse | Sort-Object FullName | ForEach-Object {
    $rel = $_.FullName.Substring($gdalRoot.Length).TrimStart('\', '/').Replace('\', '/')
    $entries.Add([PSCustomObject]@{ Rel = "gdal-data/$rel"; Full = $_.FullName })
}

# 2. Serialize uncompressed payload into a MemoryStream
$payloadStream = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($payloadStream, [System.Text.Encoding]::UTF8, $true)
$bw.Write([uint32]$entries.Count)
foreach ($e in $entries) {
    $relBytes = [System.Text.Encoding]::UTF8.GetBytes($e.Rel)
    $fileBytes = [System.IO.File]::ReadAllBytes($e.Full)
    $bw.Write([uint32]$relBytes.Length)
    $bw.Write($relBytes)
    $bw.Write([uint64]$fileBytes.LongLength)
    $bw.Write($fileBytes)
}
$bw.Dispose()
$uncompressedBytes = $payloadStream.ToArray()
$payloadStream.Dispose()

# 3. Compress with raw deflate (RFC 1951, matches zlib inflateInit2(-MAX_WBITS))
$compStream = New-Object System.IO.MemoryStream
$deflate = New-Object System.IO.Compression.DeflateStream($compStream, [System.IO.Compression.CompressionLevel]::Optimal, $true)
$deflate.Write($uncompressedBytes, 0, $uncompressedBytes.Length)
$deflate.Dispose()
$compressedBytes = $compStream.ToArray()
$compStream.Dispose()

# 4. Compute 64-bit SHA256-derived hash (first 8 bytes) for stable cache folder naming
$sha = [System.Security.Cryptography.SHA256]::Create()
$digest = $sha.ComputeHash($compressedBytes)
$sha.Dispose()
$bundleHash = [System.BitConverter]::ToUInt64($digest, 0)

# 5. Write final bundle file
$outParent = Split-Path $OutputFile -Parent
if ($outParent -and -not (Test-Path $outParent)) {
    New-Item -ItemType Directory -Path $outParent -Force | Out-Null
}
$outFs = [System.IO.File]::Create($OutputFile)
$outBw = New-Object System.IO.BinaryWriter($outFs)
$outBw.Write([System.Text.Encoding]::ASCII.GetBytes("LPRUN001"))
$outBw.Write([uint64]$uncompressedBytes.LongLength)
$outBw.Write([uint64]$compressedBytes.LongLength)
$outBw.Write([uint64]$bundleHash)
$outBw.Write($compressedBytes)
$outBw.Dispose()
$outFs.Dispose()

$mbRaw = [math]::Round($uncompressedBytes.LongLength / 1MB, 2)
$mbComp = [math]::Round($compressedBytes.LongLength / 1MB, 2)
Write-Host ("Packed {0} runtime files: {1} MB -> {2} MB ({3})" -f $entries.Count, $mbRaw, $mbComp, $OutputFile)
