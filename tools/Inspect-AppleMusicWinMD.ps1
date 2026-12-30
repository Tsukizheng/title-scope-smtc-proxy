[CmdletBinding()]
param(
    [string]$InstallDir = "",
    [string]$OutputDir = (Join-Path (Get-Location) "am-winmd-dump")
)

$ErrorActionPreference = "Stop"

# If running under Windows PowerShell 5.1 and pwsh (PowerShell 7+) is available,
# re-invoke under pwsh so System.Reflection.Metadata is natively available.
if ($PSVersionTable.PSEdition -ne "Core") {
    $pwshCmd = Get-Command pwsh -ErrorAction SilentlyContinue
    if ($pwshCmd) {
        $forwardArgs = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $PSCommandPath, "-OutputDir", $OutputDir)
        if ($InstallDir) { $forwardArgs += @("-InstallDir", $InstallDir) }
        & $pwshCmd.Source @forwardArgs
        exit $LASTEXITCODE
    }
}

# 1. Locate Apple Music MSIX install directory
$pkg = $null
if (-not $InstallDir) {
    $pkg = Get-AppxPackage -Name "AppleInc.AppleMusicWin" -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $pkg) {
        $pkg = Get-AppxPackage | Where-Object { $_.Name -like "*AppleMusic*" } | Select-Object -First 1
    }
    if (-not $pkg) {
        throw "Could not find Apple Music AppxPackage. Pass -InstallDir explicitly."
    }
    $InstallDir = $pkg.InstallLocation
}

if (-not (Test-Path -LiteralPath $InstallDir)) {
    throw "Install directory not found: $InstallDir"
}

New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
$summaryPath = Join-Path $OutputDir "summary.txt"
$fullPath = Join-Path $OutputDir "full.txt"

$headerLines = New-Object System.Collections.Generic.List[string]
$headerLines.Add("=== Apple Music Windows Metadata Inspection ===")
if ($pkg) {
    $headerLines.Add("PackageFullName : $($pkg.PackageFullName)")
    $headerLines.Add("Version         : $($pkg.Version)")
}
$headerLines.Add("InstallLocation : $InstallDir")
$headerLines.Add("PowerShell      : $($PSVersionTable.PSEdition) $($PSVersionTable.PSVersion)")
$headerLines.Add("")

$allWinmds = Get-ChildItem -LiteralPath $InstallDir -Filter "*.winmd" -File -ErrorAction SilentlyContinue | Sort-Object Name
$ampDlls = Get-ChildItem -LiteralPath $InstallDir -Filter "AMP*.dll" -File -ErrorAction SilentlyContinue | Sort-Object Name
$otherDlls = Get-ChildItem -LiteralPath $InstallDir -Filter "*.dll" -File -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -match "(?i)music|apple|amp|cfnetwork|curl|http|sqlite|media|playback|catalog|library" } |
    Sort-Object Name

$headerLines.Add("--- All .winmd files ($($allWinmds.Count)) ---")
foreach ($f in $allWinmds) {
    $headerLines.Add(("  {0,-48} {1,10:N0} bytes" -f $f.Name, $f.Length))
}
$headerLines.Add("")
$headerLines.Add("--- Relevant DLLs ($($otherDlls.Count)) ---")
foreach ($f in $otherDlls) {
    $headerLines.Add(("  {0,-48} {1,10:N0} bytes" -f $f.Name, $f.Length))
}
$headerLines.Add("")

# Filter to Apple / non-Microsoft WinMD files
$targetWinmds = $allWinmds | Where-Object {
    $_.Name -notlike "Microsoft.*" -and $_.Name -notlike "Windows.*"
}

$keywordPattern = "(?i)NowPlaying|Player|Track|Song|Album|Artist|Playlist|Library|Catalog|Media|Item|Metadata|Title|Name|Display|Header|Lockup|Shelf|Search|Queue|Collection|Profile|Artwork|Lyrics|Store|Content|Model|ViewModel|Service"

$fullLines = New-Object System.Collections.Generic.List[string]
$summaryLines = New-Object System.Collections.Generic.List[string]
foreach ($line in $headerLines) {
    $fullLines.Add($line)
    $summaryLines.Add($line)
}

function Parse-WinMdWithMetadataReader {
    param([string]$WinMdPath)

    $results = New-Object System.Collections.Generic.List[object]
    $fs = [System.IO.File]::OpenRead($WinMdPath)
    try {
        $peReader = New-Object System.Reflection.PortableExecutable.PEReader($fs)
        try {
            if (-not $peReader.HasMetadata) { return $results }
            $md = [System.Reflection.Metadata.PEReaderExtensions]::GetMetadataReader($peReader)

            foreach ($tdHandle in $md.TypeDefinitions) {
                $td = $md.GetTypeDefinition($tdHandle)
                $ns = $md.GetString($td.Namespace)
                $name = $md.GetString($td.Name)
                if ($name -eq "<Module>") { continue }
                $fullName = if ($ns) { "$ns.$name" } else { $name }
                $isInterface = (($td.Attributes -band [System.Reflection.TypeAttributes]::Interface) -ne 0)

                # Extract GuidAttribute if present
                $guidStr = ""
                foreach ($caHandle in $td.GetCustomAttributes()) {
                    $ca = $md.GetCustomAttribute($caHandle)
                    $ctor = $ca.Constructor
                    $attrTypeName = ""
                    if ($ctor.Kind -eq [System.Reflection.Metadata.HandleKind]::MemberReference) {
                        $mr = $md.GetMemberReference([System.Reflection.Metadata.MemberReferenceHandle]$ctor)
                        if ($mr.Parent.Kind -eq [System.Reflection.Metadata.HandleKind]::TypeReference) {
                            $tr = $md.GetTypeReference([System.Reflection.Metadata.TypeReferenceHandle]$mr.Parent)
                            $attrTypeName = $md.GetString($tr.Name)
                        }
                    }
                    if ($attrTypeName -eq "GuidAttribute") {
                        $bytes = $md.GetBlobBytes($ca.Value)
                        if ($bytes.Length -ge 18 -and $bytes[0] -eq 1 -and $bytes[1] -eq 0) {
                            $gBytes = New-Object byte[] 16
                            [Array]::Copy($bytes, 2, $gBytes, 0, 16)
                            $guidStr = ([Guid]::new($gBytes)).ToString("D")
                        }
                    }
                }

                # Implemented interfaces
                $ifaces = New-Object System.Collections.Generic.List[string]
                foreach ($iiHandle in $td.GetInterfaceImplementations()) {
                    $ii = $md.GetInterfaceImplementation($iiHandle)
                    $ih = $ii.Interface
                    if ($ih.Kind -eq [System.Reflection.Metadata.HandleKind]::TypeDefinition) {
                        $itd = $md.GetTypeDefinition([System.Reflection.Metadata.TypeDefinitionHandle]$ih)
                        $ifaces.Add("$($md.GetString($itd.Namespace)).$($md.GetString($itd.Name))")
                    } elseif ($ih.Kind -eq [System.Reflection.Metadata.HandleKind]::TypeReference) {
                        $itr = $md.GetTypeReference([System.Reflection.Metadata.TypeReferenceHandle]$ih)
                        $ifaces.Add("$($md.GetString($itr.Namespace)).$($md.GetString($itr.Name))")
                    }
                }

                # Methods (in declaration order => vtable slots 6+ for WinRT interfaces)
                $methods = New-Object System.Collections.Generic.List[string]
                $slot = 6
                foreach ($mHandle in $td.GetMethods()) {
                    $m = $md.GetMethodDefinition($mHandle)
                    $mName = $md.GetString($m.Name)
                    if ($isInterface) {
                        $methods.Add("[$slot] $mName")
                        $slot++
                    } else {
                        $methods.Add($mName)
                    }
                }

                # Properties
                $props = New-Object System.Collections.Generic.List[string]
                foreach ($pHandle in $td.GetProperties()) {
                    $p = $md.GetPropertyDefinition($pHandle)
                    $props.Add($md.GetString($p.Name))
                }

                $results.Add([pscustomobject]@{
                    FullName    = $fullName
                    Kind        = if ($isInterface) { "interface" } else { "class/struct" }
                    Guid        = $guidStr
                    Interfaces  = $ifaces
                    Properties  = $props
                    Methods     = $methods
                })
            }
        } finally {
            $peReader.Dispose()
        }
    } finally {
        $fs.Dispose()
    }
    return $results
}

function Parse-WinMdWithReflectionFallback {
    param([string]$WinMdPath, [string]$BaseDir)

    $results = New-Object System.Collections.Generic.List[object]
    $resolveHandler = [EventHandler[System.Runtime.InteropServices.WindowsRuntime.NamespaceResolveEventArgs]]{
        param($sender, $e)
        $candidates = @(
            (Join-Path $BaseDir "$($e.NamespaceName).winmd"),
            (Join-Path "$env:WINDIR\System32\WinMetadata" "$($e.NamespaceName).winmd")
        )
        # Also try prefix matching (e.g. AMP.Services.Foo -> AMP.Services.winmd)
        $parts = $e.NamespaceName.Split('.')
        for ($i = $parts.Length - 1; $i -ge 1; $i--) {
            $prefix = ($parts[0..($i - 1)] -join '.')
            $candidates += (Join-Path $BaseDir "$prefix.winmd")
            $candidates += (Join-Path "$env:WINDIR\System32\WinMetadata" "$prefix.winmd")
        }
        foreach ($c in $candidates | Select-Object -Unique) {
            if (Test-Path -LiteralPath $c) {
                $e.ResolvedAssemblies.Add([System.Reflection.Assembly]::ReflectionOnlyLoadFrom($c))
                break
            }
        }
    }
    [System.Runtime.InteropServices.WindowsRuntime.WindowsRuntimeMetadata]::add_ReflectionOnlyNamespaceResolve($resolveHandler)
    try {
        $asm = [System.Reflection.Assembly]::ReflectionOnlyLoadFrom($WinMdPath)
        $types = @()
        try {
            $types = $asm.GetTypes()
        } catch [System.Reflection.ReflectionTypeLoadException] {
            $types = $_.Exception.Types | Where-Object { $_ -ne $null }
        }
        foreach ($t in $types) {
            $props = New-Object System.Collections.Generic.List[string]
            try {
                foreach ($p in $t.GetProperties([System.Reflection.BindingFlags]"Public,NonPublic,Instance,Static,DeclaredOnly")) {
                    $props.Add($p.Name)
                }
            } catch {}
            $methods = New-Object System.Collections.Generic.List[string]
            try {
                $slot = 6
                foreach ($m in $t.GetMethods([System.Reflection.BindingFlags]"Public,NonPublic,Instance,Static,DeclaredOnly")) {
                    if ($t.IsInterface) {
                        $methods.Add("[$slot] $($m.Name)")
                        $slot++
                    } else {
                        $methods.Add($m.Name)
                    }
                }
            } catch {}
            $results.Add([pscustomobject]@{
                FullName    = $t.FullName
                Kind        = if ($t.IsInterface) { "interface" } else { "class/struct" }
                Guid        = ""
                Interfaces  = @()
                Properties  = $props
                Methods     = $methods
            })
        }
    } finally {
        [System.Runtime.InteropServices.WindowsRuntime.WindowsRuntimeMetadata]::remove_ReflectionOnlyNamespaceResolve($resolveHandler)
    }
    return $results
}

$useMetadataReader = ($null -ne ("System.Reflection.Metadata.MetadataReader" -as [type]))

foreach ($wm in $targetWinmds) {
    $fullLines.Add("======================================================================")
    $fullLines.Add("WINMD: $($wm.Name)")
    $fullLines.Add("======================================================================")

    $summaryLines.Add("======================================================================")
    $summaryLines.Add("WINMD: $($wm.Name)")
    $summaryLines.Add("======================================================================")

    $types = if ($useMetadataReader) {
        Parse-WinMdWithMetadataReader -WinMdPath $wm.FullName
    } else {
        Parse-WinMdWithReflectionFallback -WinMdPath $wm.FullName -BaseDir $InstallDir
    }

    $fullLines.Add("Total types: $($types.Count)")
    $summaryLines.Add("Total types: $($types.Count)")
    $matchedCount = 0

    foreach ($t in ($types | Sort-Object FullName)) {
        $guidPart = if ($t.Guid) { " [IID=$($t.Guid)]" } else { "" }
        $typeHeader = "  $($t.Kind) $($t.FullName)$guidPart"
        $fullLines.Add($typeHeader)
        if ($t.Interfaces.Count -gt 0) {
            $fullLines.Add("    implements: $($t.Interfaces -join ', ')")
        }
        if ($t.Properties.Count -gt 0) {
            $fullLines.Add("    properties: $($t.Properties -join ', ')")
        }
        if ($t.Methods.Count -gt 0) {
            $fullLines.Add("    methods   : $($t.Methods -join ', ')")
        }

        $isInteresting = ($t.FullName -match $keywordPattern) -or
            (($t.Properties -join ' ') -match "(?i)Title|Artist|Album|Track|Song|ISRC|StoreId|CatalogId|DisplayName|Subtitle")
        if ($isInteresting) {
            $matchedCount++
            $summaryLines.Add($typeHeader)
            if ($t.Interfaces.Count -gt 0) {
                $summaryLines.Add("    implements: $($t.Interfaces -join ', ')")
            }
            if ($t.Properties.Count -gt 0) {
                $summaryLines.Add("    properties: $($t.Properties -join ', ')")
            }
            $interestingMethods = $t.Methods | Where-Object { $_ -match "(?i)get_|put_|Title|Name|Artist|Album|Track|Song|Item|Metadata|NowPlaying|Catalog|Library|Search|ISRC" }
            if ($interestingMethods) {
                $summaryLines.Add("    methods   : $($interestingMethods -join ', ')")
            }
        }
    }
    $summaryLines.Add("Matched interesting types: $matchedCount")
    $summaryLines.Add("")
    $fullLines.Add("")
}

$fullLines | Set-Content -LiteralPath $fullPath -Encoding UTF8
$summaryLines | Set-Content -LiteralPath $summaryPath -Encoding UTF8

Write-Host ""
Write-Host "Done! Reports written to:" -ForegroundColor Green
Write-Host "  Summary: $summaryPath"
Write-Host "  Full   : $fullPath"
Write-Host ""
Write-Host "Preview (first 60 lines of summary.txt):" -ForegroundColor Cyan
Get-Content -LiteralPath $summaryPath -TotalCount 60
