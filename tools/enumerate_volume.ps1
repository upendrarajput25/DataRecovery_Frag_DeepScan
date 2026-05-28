# =============================================================================
#  tools/enumerate_volume.ps1
#
#  Walks a logical volume (e.g. F:\) and produces a ground-truth CSV of
#  every file with its fragmentation details and SHA-256 hash:
#
#      Path,Size,Extension,Sha256,Fragmented,FragmentCount,
#      FirstClusterLcn,ExtentChain
#
#  Where ExtentChain is "vcn:count:lcn,vcn:count:lcn,..." in cluster units.
#  A file with FragmentCount == 1 is contiguous; > 1 is fragmented.
#
#  Uses FSCTL_GET_RETRIEVAL_POINTERS via P/Invoke, so works on FAT32 / exFAT
#  / NTFS / ReFS alike. Run from a PowerShell with permissions to read the
#  files (admin recommended for system-protected volumes).
#
#  Usage:
#     pwsh -File tools/enumerate_volume.ps1 -Volume F:\ -OutputCsv ground_truth.csv
#     pwsh -File tools/enumerate_volume.ps1 -Volume F:\ -OutputCsv gt.csv -SkipHash
# =============================================================================

[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)]
    [string]$Volume,

    [Parameter(Mandatory=$true)]
    [string]$OutputCsv,

    [switch]$SkipHash,                  # skip SHA-256 (much faster on large data)

    [int]$MaxExtentChainEntries = 64    # truncate very long chains in CSV
)

# -----------------------------------------------------------------------------
#  P/Invoke to Win32 - FSCTL_GET_RETRIEVAL_POINTERS works on FAT32 too.
# -----------------------------------------------------------------------------
$signature = @'
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Collections.Generic;

public static class FsExtents
{
    private const uint GENERIC_READ            = 0x80000000;
    private const uint FILE_SHARE_READ         = 0x00000001;
    private const uint FILE_SHARE_WRITE        = 0x00000002;
    private const uint FILE_SHARE_DELETE       = 0x00000004;
    private const uint OPEN_EXISTING           = 3;
    private const uint FILE_FLAG_BACKUP_SEMANTICS = 0x02000000;
    private const uint FSCTL_GET_RETRIEVAL_POINTERS = 0x00090073;
    private const int  ERROR_HANDLE_EOF         = 38;
    private const int  ERROR_MORE_DATA          = 234;

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr CreateFileW(
        string lpFileName, uint dwDesiredAccess, uint dwShareMode,
        IntPtr lpSecurityAttributes, uint dwCreationDisposition,
        uint dwFlagsAndAttributes, IntPtr hTemplateFile);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CloseHandle(IntPtr hObject);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool DeviceIoControl(
        IntPtr hDevice, uint dwIoControlCode,
        IntPtr lpInBuffer, uint nInBufferSize,
        IntPtr lpOutBuffer, uint nOutBufferSize,
        out uint lpBytesReturned, IntPtr lpOverlapped);

    public struct Extent
    {
        public long Vcn;
        public long Length;     // in clusters
        public long Lcn;        // -1 == sparse / virtual / "no actual cluster"
    }

    public static List<Extent> Query(string path, out string error)
    {
        error = null;
        var result = new List<Extent>();
        IntPtr h = CreateFileW(path, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            IntPtr.Zero, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, IntPtr.Zero);
        if (h == IntPtr.Zero || h == new IntPtr(-1))
        {
            error = "CreateFile err=" + Marshal.GetLastWin32Error();
            return result;
        }
        try
        {
            long startVcn = 0;
            int bufSize = 64 * 1024;     // 4000+ extents per round
            IntPtr inBuf  = Marshal.AllocHGlobal(8);
            IntPtr outBuf = Marshal.AllocHGlobal(bufSize);
            try
            {
                while (true)
                {
                    Marshal.WriteInt64(inBuf, startVcn);
                    uint bytesReturned;
                    bool ok = DeviceIoControl(h, FSCTL_GET_RETRIEVAL_POINTERS,
                        inBuf, 8, outBuf, (uint)bufSize, out bytesReturned, IntPtr.Zero);
                    int err = Marshal.GetLastWin32Error();
                    // Output layout: ExtentCount(u32) + reserved(u32) + StartingVcn(i64) +
                    // ExtentCount * { NextVcn(i64), Lcn(i64) }
                    int extentCount = Marshal.ReadInt32(outBuf, 0);
                    long firstVcn   = Marshal.ReadInt64(outBuf, 8);
                    long currentVcn = firstVcn;
                    int payloadOffset = 16;
                    for (int i = 0; i < extentCount; i++)
                    {
                        long nextVcn = Marshal.ReadInt64(outBuf, payloadOffset);
                        long lcn     = Marshal.ReadInt64(outBuf, payloadOffset + 8);
                        var ex = new Extent {
                            Vcn = currentVcn, Length = nextVcn - currentVcn, Lcn = lcn
                        };
                        result.Add(ex);
                        currentVcn = nextVcn;
                        payloadOffset += 16;
                    }
                    if (ok || err == ERROR_HANDLE_EOF) break;
                    if (err == ERROR_MORE_DATA)
                    {
                        startVcn = currentVcn;
                        continue;
                    }
                    error = "DeviceIoControl err=" + err;
                    break;
                }
            }
            finally
            {
                Marshal.FreeHGlobal(inBuf);
                Marshal.FreeHGlobal(outBuf);
            }
        }
        finally
        {
            CloseHandle(h);
        }
        return result;
    }
}
'@

if (-not ([System.Management.Automation.PSTypeName]'FsExtents').Type) {
    Add-Type -TypeDefinition $signature -Language CSharp
}

# -----------------------------------------------------------------------------
#  Volume info
# -----------------------------------------------------------------------------
$volRoot = $Volume.TrimEnd('\') + '\'
if (-not (Test-Path $volRoot)) {
    Write-Error "Volume not accessible: $volRoot"
    exit 1
}
$letter = $volRoot.Substring(0,1)
$vol = Get-Volume -DriveLetter $letter -ErrorAction Stop
$clusterSize = [int]$vol.AllocationUnitSize
if ($clusterSize -le 0) { $clusterSize = 4096 }     # FAT32 default
Write-Host ("Volume:        {0}" -f $volRoot)
Write-Host ("File system:   {0}" -f $vol.FileSystem)
Write-Host ("Size:          {0:n0} bytes" -f $vol.Size)
Write-Host ("Cluster size:  {0} bytes" -f $clusterSize)

# -----------------------------------------------------------------------------
#  Walk
# -----------------------------------------------------------------------------
Write-Host "Enumerating files..." -ForegroundColor Cyan
$files = Get-ChildItem -Path $volRoot -Recurse -File -Force -ErrorAction SilentlyContinue
$total = ($files | Measure-Object).Count
Write-Host ("Found {0} files" -f $total)

$rows = New-Object System.Collections.Generic.List[object]
$idx = 0
$tStart = Get-Date

foreach ($f in $files) {
    $idx++
    if (($idx % 50) -eq 0 -or $idx -eq $total) {
        $pct = [math]::Round(100.0 * $idx / [math]::Max(1,$total), 1)
        Write-Host ("  [{0,3:n0}%] {1}/{2}  {3}" -f $pct, $idx, $total, $f.Name)
    }

    $err = $null
    $extents = [FsExtents]::Query($f.FullName, [ref]$err)
    if ($extents.Count -eq 0 -and $err) {
        # Couldn't read; record what we know.
        $rows.Add([pscustomobject]@{
            Path             = $f.FullName
            Size             = $f.Length
            Extension        = $f.Extension.TrimStart('.').ToLower()
            Sha256           = ''
            Fragmented       = ''
            FragmentCount    = 0
            FirstClusterLcn  = ''
            ExtentChain      = "ERROR: $err"
        })
        continue
    }

    $fragmented   = $extents.Count -gt 1
    $firstLcn     = if ($extents.Count -gt 0) { $extents[0].Lcn } else { -1 }
    $chainEntries = $extents | ForEach-Object {
        ('{0}:{1}:{2}' -f $_.Vcn, $_.Length, $_.Lcn)
    }
    if ($chainEntries.Count -gt $MaxExtentChainEntries) {
        $chainEntries = ($chainEntries | Select-Object -First $MaxExtentChainEntries) +
                        ('...({0} more)' -f ($chainEntries.Count - $MaxExtentChainEntries))
    }
    $chain = ($chainEntries -join ',')

    $sha = ''
    if (-not $SkipHash -and $f.Length -gt 0) {
        try {
            $sha = (Get-FileHash -Algorithm SHA256 -Path $f.FullName -ErrorAction Stop).Hash
        } catch {
            $sha = ''
        }
    }

    $rows.Add([pscustomobject]@{
        Path             = $f.FullName
        Size             = $f.Length
        Extension        = $f.Extension.TrimStart('.').ToLower()
        Sha256           = $sha
        Fragmented       = $fragmented
        FragmentCount    = $extents.Count
        FirstClusterLcn  = $firstLcn
        ExtentChain      = $chain
    })
}

$elapsed = (Get-Date) - $tStart
Write-Host ("Done in {0:n1} s" -f $elapsed.TotalSeconds) -ForegroundColor Green

# -----------------------------------------------------------------------------
#  Save and summarise
# -----------------------------------------------------------------------------
$rows | Export-Csv -NoTypeInformation -Path $OutputCsv -Encoding UTF8

$contig = ($rows | Where-Object { $_.FragmentCount -eq 1 }).Count
$frag   = ($rows | Where-Object { $_.FragmentCount -gt 1 }).Count
$err    = ($rows | Where-Object { $_.FragmentCount -eq 0 }).Count
$totalBytes  = ($rows | Measure-Object Size -Sum).Sum
Write-Host ""
Write-Host "Ground-truth summary:" -ForegroundColor Cyan
Write-Host ("  total files     : {0}" -f $rows.Count)
Write-Host ("  contiguous      : {0}" -f $contig)
Write-Host ("  fragmented      : {0}" -f $frag)
Write-Host ("  errors / empty  : {0}" -f $err)
Write-Host ("  total bytes     : {0:n0}" -f $totalBytes)
Write-Host ""
Write-Host "By extension:"
$rows | Group-Object Extension |
    Sort-Object Count -Descending |
    ForEach-Object {
        $cContig = ($_.Group | Where-Object { $_.FragmentCount -eq 1 }).Count
        $cFrag   = ($_.Group | Where-Object { $_.FragmentCount -gt 1 }).Count
        $bytes   = ($_.Group | Measure-Object Size -Sum).Sum
        Write-Host ("  {0,-8}  total {1,4}   contig {2,4}   frag {3,4}   bytes {4:n0}" `
            -f $_.Name, $_.Count, $cContig, $cFrag, $bytes)
    }
Write-Host ""
Write-Host ("CSV written to {0}" -f (Resolve-Path $OutputCsv))
