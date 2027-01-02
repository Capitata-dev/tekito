# Installs TEKITO from an extracted package:
#   %ProgramFiles%\TEKITO            TEKITO.exe, Tekito.Tsf.dll, settings-ui
#                                    (only administrators can change it)
#   %LOCALAPPDATA%\TEKITO\data       Data Packs, for the current user
# registers the input method, adds it to the English keyboard list and makes
# a Start menu shortcut to Settings. Needs an administrator PowerShell unless
# -SkipRegistration is given. The user's dictionary, learning and settings in
# %LOCALAPPDATA%\TEKITO are never touched.
#
# -Part splits it for setup, which runs the user's parts as the user and only
# the program's part as administrator: data (the Data Packs, in the user's
# folder), program (Program Files and the registration), finish (the keyboard
# list, Start menu, Installed apps and AI model, for the user). all (the
# default) does the three in turn, as an administrator PowerShell does.
#
# -Japanese adds Japanese input: it downloads the Japanese Data Packs named in
# package-manifest.json (or takes them from -JapaneseDataPath), checks their
# SHA-256, and adds TEKITO to the Japanese keyboard list in place of the
# English one; TEKITO for Japanese has Auto and Direct for English. Pass
# -KeepEnglishProfile to keep both. Exit code 20: the download failed;
# 21: the downloaded file did not match. -AiModel light|strong (with
# Japanese) also downloads that AI model and turns it on; exit code 30: TEKITO
# is installed, but the AI model could not be (Settings offers it again).
[CmdletBinding()]
param(
    [string]$SourceRoot = $PSScriptRoot,
    [string]$InstallRoot = (Join-Path $env:ProgramFiles "TEKITO"),
    [bool]$StartMenuShortcut = $true,
    [bool]$Japanese = $false,
    [string]$JapaneseDataPath,
    [bool]$KeepEnglishProfile = $false,
    [bool]$PreserveProfiles = $false,
    [switch]$Repair,
    [string]$SettingsCodeFile = "",
    [string]$RescueDbPath = "",
    [string]$RescueKeyPath = "",
    [string]$RescueCodeFile = "",
    [ValidateSet("", "light", "strong")]
    [string]$AiModel = "",
    [switch]$SkipDataPacks,
    [switch]$SkipRegistration,
    [switch]$SkipPrerequisiteCheck,
    [ValidateSet("all", "data", "program", "finish")]
    [string]$Part = "all",
    # Where setup reads how far the install is: "<stage> <fraction>".
    [string]$ProgressFile = ""
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest
# Windows PowerShell 5.1 leaves $PSScriptRoot empty in a parameter's
# default when the script is run with -File.
if (-not $SourceRoot) { $SourceRoot = $PSScriptRoot }

$tip = "0409:{6F67E5C8-A873-4B69-8EC3-26DF00F642F1}{8D99240A-5C9C-4ED8-8DE4-85F21DF23763}"
$japaneseTip = "0411:{6F67E5C8-A873-4B69-8EC3-26DF00F642F1}{2876747C-FA52-4CCC-B308-F406190F8CDE}"
$msJapaneseImeTip = "0411:{03B5835F-F03C-411B-9CE2-AA23E1171E36}{A76C93D9-5523-4E90-AAFA-4DB112F9AC76}"
# Windows' own programs by their full paths, not through PATH or WINDIR.
$system32 = [Environment]::SystemDirectory
$regsvr32 = Join-Path $system32 "regsvr32.exe"
$icacls = Join-Path $system32 "icacls.exe"
$startMenu = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\TEKITO"
$uninstallKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\TEKITO"

# Start-Process joins the arguments with spaces as they are: a path with a
# space in it (C:\Program Files) goes in quotes.
function Invoke-Regsvr32([string[]]$Arguments) {
    $quoted = @($Arguments | ForEach-Object { if ($_ -match '\s') { '"{0}"' -f $_ } else { $_ } })
    $process = Start-Process $regsvr32 -ArgumentList $quoted -WindowStyle Hidden -Wait -PassThru
    return $process.ExitCode
}

function Grant-AppContainerRead([string]$Folder) {
    # Store apps, Settings and the Start menu's search run in an app
    # container; the input method loads in them and needs to read the
    # program and its Data Packs (never user.db, which they cannot open).
    if (-not (Test-Path -LiteralPath $Folder)) { return }
    foreach ($sid in @("*S-1-15-2-1", "*S-1-15-2-2")) {
        & $icacls $Folder /grant "${sid}:(OI)(CI)(RX)" /Q | Out-Null
        if ($LASTEXITCODE -ne 0) { Write-Warning "Could not let apps read $Folder (icacls returned $LASTEXITCODE)." }
    }
}

# Only administrators and the system change the program; everyone (apps in
# an app container too) runs and reads it.
function Protect-InstallFolder([string]$Folder) {
    & $icacls $Folder /inheritance:r /grant:r "*S-1-5-18:(OI)(CI)F" "*S-1-5-32-544:(OI)(CI)F" `
        "*S-1-5-32-545:(OI)(CI)RX" "*S-1-15-2-1:(OI)(CI)RX" "*S-1-15-2-2:(OI)(CI)RX" /Q | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "The install folder could not be protected (icacls returned $LASTEXITCODE)." }
}

# Deletes a folder, never through a link or junction in it (only the link
# itself goes). Apps that take text input keep the input method DLL loaded,
# so it cannot be deleted while they run. It can be renamed, though: move
# such files out of the way and let the next install, uninstall or sign-in
# remove them.
function Remove-InstalledFiles([string]$Root) {
    if (-not (Test-Path -LiteralPath $Root)) { return }
    if ((Get-Item -LiteralPath $Root -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) { return }
    $folders = New-Object System.Collections.Generic.List[string]
    $pending = New-Object System.Collections.Stack
    $pending.Push($Root)
    while ($pending.Count -gt 0) {
        $folder = $pending.Pop()
        $folders.Add($folder)
        foreach ($item in @(Get-ChildItem -LiteralPath $folder -Force)) {
            if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
                try { if ($item.PSIsContainer) { [IO.Directory]::Delete($item.FullName) } else { [IO.File]::Delete($item.FullName) } } catch { }
            } elseif ($item.PSIsContainer) {
                $pending.Push($item.FullName)
            } else {
                try {
                    Remove-Item -LiteralPath $item.FullName -Force -ErrorAction Stop
                } catch {
                    try {
                        Rename-Item -LiteralPath $item.FullName ("{0}.old-{1}" -f $item.Name, [guid]::NewGuid().ToString("N")) -ErrorAction Stop
                    } catch { }
                }
            }
        }
    }
    # The folders left empty, the deepest first.
    foreach ($folder in @($folders | Sort-Object { $_.Length } -Descending)) {
        try { [IO.Directory]::Delete($folder) } catch { }
    }
}

function Remove-InputMethodTip([string[]]$Tips) {
    $languages = Get-WinUserLanguageList
    $changed = $false
    foreach ($language in $languages) {
        foreach ($oneTip in $Tips) {
            if ($language.InputMethodTips -contains $oneTip) {
                [void]$language.InputMethodTips.Remove($oneTip)
                $changed = $true
            }
        }
    }
    if ($changed) { Set-WinUserLanguageList $languages -Force }
}

# Puts TEKITO in a language's keyboard list, adding the language if needed.
# Matches both full tags ("ja-JP") and primary subtags ("ja", which Windows
# uses for Japanese in Get-WinUserLanguageList) so updates never recreate the
# language entry and re-add Microsoft Japanese IME. Returns whether it changed.
function Add-InputMethodTip($Languages, [string]$LanguageTag, [string]$Tip) {
    foreach ($existing in $Languages) {
        if ($existing.InputMethodTips -contains $Tip) { return $false }
    }
    $primary = ($LanguageTag -split '-')[0]
    $language = $Languages | Where-Object { $_.LanguageTag -ieq $LanguageTag -or $_.LanguageTag -ieq $primary } | Select-Object -First 1
    if (-not $language) {
        $language = (New-WinUserLanguageList $LanguageTag)[0]
        $Languages.Add($language)
    }
    $language.InputMethodTips.Add($Tip)
    return $true
}

function Test-MsJapaneseImeAbsent {
    try {
        $languages = Get-WinUserLanguageList
        $ja = $languages | Where-Object { $_.LanguageTag -ieq "ja" -or $_.LanguageTag -ieq "ja-JP" } | Select-Object -First 1
        return [bool]($ja -and ($ja.InputMethodTips -notcontains $msJapaneseImeTip))
    } catch {
        return $false
    }
}

function Test-EnglishTipAbsent {
    try {
        $languages = Get-WinUserLanguageList
        foreach ($language in $languages) {
            if ($language.InputMethodTips -contains $tip) { return $false }
        }
        return $true
    } catch {
        return $false
    }
}

function Clear-TekitoInputMethodOverride([string[]]$Tips) {
    try {
        $keyPath = "HKCU:\Control Panel\International\User Profile"
        $item = Get-ItemProperty -LiteralPath $keyPath -Name "InputMethodOverride" -ErrorAction SilentlyContinue
        if (-not $item -or -not $item.InputMethodOverride) { return }
        $current = [string]$item.InputMethodOverride
        foreach ($oneTip in $Tips) {
            if ($current -ieq $oneTip) {
                Remove-ItemProperty -LiteralPath $keyPath -Name "InputMethodOverride" -ErrorAction SilentlyContinue
                return
            }
        }
    } catch { }
}

function Disable-EnglishLayoutOrTip([string]$EnglishTip) {
    try {
        if (-not ("TekitoSetup.InputDll" -as [type])) {
            Add-Type -Namespace TekitoSetup -Name InputDll -MemberDefinition @'
[DllImport("input.dll", CharSet = CharSet.Unicode)]
public static extern bool InstallLayoutOrTip(string psz, uint dwFlags);
'@
        }
        [void][TekitoSetup.InputDll]::InstallLayoutOrTip($EnglishTip, 1)
    } catch { }
}

# How far the install is, for setup's progress bar: the stage (check,
# download, unpack, packs, program, finish, ai) and how much of it is done
# (0 to 1). Nothing when setup did not ask; never stops the install.
function Set-SetupProgress([string]$Stage, [double]$Done) {
    if (-not $ProgressFile) { return }
    try {
        $text = $Stage + " " + [Math]::Min(1.0, [Math]::Max(0.0, $Done)).ToString("0.000", [Globalization.CultureInfo]::InvariantCulture)
        [IO.File]::WriteAllText($ProgressFile, $text, [Text.Encoding]::ASCII)
    } catch { }
}

# A download read a piece at a time, telling setup how much has come.
function Save-Download([string]$Url, [string]$Path) {
    $request = [Net.HttpWebRequest]::Create($Url)
    $request.UserAgent = "TEKITO setup"
    $response = $request.GetResponse()
    try {
        $total = $response.ContentLength
        $from = $response.GetResponseStream()
        $to = [IO.File]::Create($Path)
        try {
            $buffer = New-Object byte[] 1048576
            $done = [long]0
            $told = -1
            while (($read = $from.Read($buffer, 0, $buffer.Length)) -gt 0) {
                $to.Write($buffer, 0, $read)
                $done += $read
                if ($total -gt 0) {
                    $permille = [int][Math]::Floor(1000.0 * $done / $total)
                    if ($permille -ne $told) {
                        $told = $permille
                        Set-SetupProgress "download" ($done / $total)
                    }
                }
            }
        } finally {
            $to.Dispose()
            $from.Dispose()
        }
    } finally {
        $response.Close()
    }
}

# The Japanese Data Packs, downloaded (or copied) and checked, unpacked into
# a new folder. Exits with 20 or 21 when they cannot be had.
function Get-JapaneseData($Manifest, [string]$LocalZip) {
    $info = if ($Manifest -and ($Manifest.PSObject.Properties.Name -contains "japanese_data")) { $Manifest.japanese_data } else { $null }
    if (-not $info -and -not $LocalZip) { throw "This package does not say where its Japanese data is." }
    $root = Join-Path ([IO.Path]::GetTempPath()) ("tekito-japanese-" + [guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Path $root -Force | Out-Null
    $zip = Join-Path $root "japanese-data.zip"
    try {
        if ($LocalZip) {
            Copy-Item -LiteralPath $LocalZip $zip
        } else {
            Write-Host "Downloading $($info.url)"
            [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor
                [Net.SecurityProtocolType]::Tls12
            Save-Download ([string]$info.url) $zip
        }
    } catch {
        Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
        Write-Host "The Japanese data could not be downloaded: $($_.Exception.Message)"
        exit 20
    }
    Set-SetupProgress "unpack" 0
    if ($info -and (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToUpperInvariant() -ne
        ([string]$info.sha256).ToUpperInvariant()) {
        Remove-Item -LiteralPath $root -Recurse -Force -ErrorAction SilentlyContinue
        Write-Host "The Japanese data does not match this package."
        exit 21
    }
    Set-SetupProgress "unpack" 0.4
    $packs = Join-Path $root "packs"
    $ProgressPreference = "SilentlyContinue"
    Expand-Archive -LiteralPath $zip -DestinationPath $packs -Force
    Set-SetupProgress "unpack" 1
    return $packs
}

# What the install did, for when it stops: %TEMP%\TEKITO-install.log.
$log = Join-Path ([IO.Path]::GetTempPath()) "TEKITO-install.log"
try { Start-Transcript -LiteralPath $log -Force | Out-Null } catch { }

$doData = $Part -in @("all", "data")
$doProgram = $Part -in @("all", "program")
$doFinish = $Part -in @("all", "finish")

$SourceRoot = (Resolve-Path $SourceRoot).Path
$packageManifestPath = Join-Path $SourceRoot "package-manifest.json"
$packageManifest = if (Test-Path -LiteralPath $packageManifestPath) {
    Get-Content -LiteralPath $packageManifestPath -Raw | ConvertFrom-Json
} else { $null }
if ($doData) { Set-SetupProgress "check" 0 }
if ($doData -and -not $SkipPrerequisiteCheck) { & (Join-Path $SourceRoot "check-prerequisites.ps1") }

if ($doProgram) {
    $sourceFiles = @("TEKITO.exe", "Tekito.Tsf.dll", "settings-ui\index.html") | ForEach-Object { Join-Path $SourceRoot $_ }
    foreach ($file in $sourceFiles) {
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "The package is incomplete: $file is missing." }
    }
}

$installRoot = [IO.Path]::GetFullPath($InstallRoot).TrimEnd('\')
# What is registered runs in every app and elevated: it goes where only
# administrators can change it. A copy that is not registered may go anywhere.
$programFiles = [IO.Path]::GetFullPath($env:ProgramFiles).TrimEnd('\') + '\'
if (-not $SkipRegistration -and -not $installRoot.StartsWith($programFiles, [StringComparison]::OrdinalIgnoreCase)) {
    throw "InstallRoot must be a folder in $env:ProgramFiles."
}
$installedDll = Join-Path $installRoot "Tekito.Tsf.dll"
$installedApp = Join-Path $installRoot "TEKITO.exe"
$dataRoot = Join-Path $env:LOCALAPPDATA "TEKITO\data"

# An install that stopped half way leaves the program without its manifest;
# it is still TEKITO's folder.
$hadExistingInstall = (Test-Path -LiteralPath (Join-Path $installRoot "install-manifest.json") -PathType Leaf) -or
    (Test-Path -LiteralPath (Join-Path $installRoot "TEKITO.exe") -PathType Leaf)
if ($doProgram) {
    # What an uninstall leaves behind counts as TEKITO's too: files apps still
    # had open, renamed *.old-* and deleted later.
    if ((Test-Path -LiteralPath $installRoot) -and -not $hadExistingInstall -and
        @(Get-ChildItem -LiteralPath $installRoot -Force | Where-Object { $_.Name -notlike "*.old-*" }).Count -gt 0) {
        throw "InstallRoot must be empty or an existing TEKITO installation."
    }
    $principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $SkipRegistration -and -not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw "Run this from an administrator PowerShell, or pass -SkipRegistration for a copy that is not registered."
    }
}

# Saves a pre-update snapshot of user.db (and user.key if encrypted) in
# %LOCALAPPDATA%\TEKITO\backups\, keeping the 3 most recent snapshots.
function Backup-UserData([string]$DataRoot) {
    $userRoot = Split-Path $DataRoot -Parent
    $dbPath = Join-Path $userRoot "user.db"
    if (-not (Test-Path -LiteralPath $dbPath -PathType Leaf)) { return }
    try {
        $backupDir = Join-Path $userRoot "backups"
        New-Item -ItemType Directory -Path $backupDir -Force | Out-Null
        $stamp = [DateTime]::Now.ToString("yyyyMMdd-HHmmss")
        Copy-Item -LiteralPath $dbPath (Join-Path $backupDir "user-$stamp.db") -Force
        $keyPath = Join-Path $userRoot "user.key"
        if (Test-Path -LiteralPath $keyPath -PathType Leaf) {
            Copy-Item -LiteralPath $keyPath (Join-Path $backupDir "user-$stamp.key") -Force
        }
        $oldDbs = @(Get-ChildItem -LiteralPath $backupDir -Filter "user-*.db" -File |
            Sort-Object LastWriteTimeUtc -Descending | Select-Object -Skip 3)
        foreach ($old in $oldDbs) {
            Remove-Item -LiteralPath $old.FullName -Force -ErrorAction SilentlyContinue
            $oldKey = [IO.Path]::ChangeExtension($old.FullName, ".key")
            Remove-Item -LiteralPath $oldKey -Force -ErrorAction SilentlyContinue
        }
    } catch {
        Write-Warning "Could not snapshot user.db before update: $($_.Exception.Message)"
    }
}

# Returns $true when the installed Japanese Data Packs already match this
# package's japanese_data SHA-256 and every expected pack is present on disk
# (with full checksum verification when -Repair is set).
function Test-JapaneseDataCurrent($Manifest, [string]$InstallRoot, [string]$DataRoot, [bool]$VerifyChecksums) {
    if (-not $Manifest -or -not ($Manifest.PSObject.Properties.Name -contains "japanese_data")) { return $false }
    $info = $Manifest.japanese_data
    $metaPath = Join-Path $InstallRoot "japanese-data.json"
    if (-not (Test-Path -LiteralPath $metaPath -PathType Leaf)) { return $false }
    try {
        $installed = Get-Content -LiteralPath $metaPath -Raw | ConvertFrom-Json
        if ([string]::IsNullOrWhiteSpace([string]$installed.sha256)) { return $false }
        if (([string]$installed.sha256).ToUpperInvariant() -ne ([string]$info.sha256).ToUpperInvariant()) { return $false }
        foreach ($packId in @($info.packs)) {
            $packDir = Join-Path $DataRoot ([string]$packId)
            $packManifestPath = Join-Path $packDir "manifest.json"
            if (-not (Test-Path -LiteralPath $packManifestPath -PathType Leaf)) { return $false }
            $pm = Get-Content -LiteralPath $packManifestPath -Raw | ConvertFrom-Json
            $dataFile = Join-Path $packDir ([string]$pm.file)
            if (-not (Test-Path -LiteralPath $dataFile -PathType Leaf)) { return $false }
            if ($VerifyChecksums) {
                $expected = ([string]$pm.sha256.file).ToUpperInvariant()
                $actual = (Get-FileHash -LiteralPath $dataFile -Algorithm SHA256).Hash.ToUpperInvariant()
                if ($actual -ne $expected) { return $false }
                if ($pm.PSObject.Properties.Name -contains "index_file") {
                    $idxFile = Join-Path $packDir ([string]$pm.index_file)
                    if (-not (Test-Path -LiteralPath $idxFile -PathType Leaf)) { return $false }
                    $actualIdx = (Get-FileHash -LiteralPath $idxFile -Algorithm SHA256).Hash.ToUpperInvariant()
                    if ($actualIdx -ne ([string]$pm.sha256.index).ToUpperInvariant()) { return $false }
                }
            }
        }
        return $true
    } catch {
        return $false
    }
}

# Fetch the Japanese data before anything changes, so a failed download
# leaves the current installation as it was. Skip the download on upgrades
# or repairs when the installed Japanese packs already match this release.
$japaneseData = $null
if ($JapaneseDataPath) { $Japanese = $true }
if ($doData -and $Japanese -and -not $SkipDataPacks) {
    if (-not $JapaneseDataPath -and (Test-JapaneseDataCurrent $packageManifest $installRoot $dataRoot ([bool]$Repair))) {
        Write-Host "Japanese Data Packs already match this release; skipping download."
    } else {
        Set-SetupProgress "download" 0
        $japaneseData = Get-JapaneseData $packageManifest $JapaneseDataPath
    }
}

$stagingRoot = $null
$backupRoot = $null
$registeredNewDll = $false
$aiFailed = $false
$settingsCodeFailed = $false
$rescueFailed = $false
try {
    # The user's part, first: the Data Packs in the user's own folder. If one
    # cannot be replaced, the installed program is left as it was.
    $msImeMarker = Join-Path (Split-Path $dataRoot -Parent) ".ms-ime-absent"
    $msImeWasAbsent = $false
    $enTipMarker = Join-Path (Split-Path $dataRoot -Parent) ".en-tip-absent"
    $enTipWasAbsent = $false
    if ($doData) {
        $msImeWasAbsent = Test-MsJapaneseImeAbsent
        $enTipWasAbsent = Test-EnglishTipAbsent
        try {
            $parentDir = Split-Path $msImeMarker -Parent
            if ($msImeWasAbsent) {
                New-Item -ItemType Directory -Path $parentDir -Force | Out-Null
                [IO.File]::WriteAllText($msImeMarker, "1", [Text.Encoding]::ASCII)
            } elseif (Test-Path -LiteralPath $msImeMarker) {
                Remove-Item -LiteralPath $msImeMarker -Force -ErrorAction SilentlyContinue
            }
            if ($enTipWasAbsent) {
                New-Item -ItemType Directory -Path $parentDir -Force | Out-Null
                [IO.File]::WriteAllText($enTipMarker, "1", [Text.Encoding]::ASCII)
            } elseif (Test-Path -LiteralPath $enTipMarker) {
                Remove-Item -LiteralPath $enTipMarker -Force -ErrorAction SilentlyContinue
            }
        } catch { }
        Get-Process -Name TEKITO, TekitoAI -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
        Backup-UserData $dataRoot
        if (-not $SkipDataPacks) {
            Set-SetupProgress "packs" 0
            & (Join-Path $SourceRoot "scripts\install-data-packs.ps1") `
                -SourceRoot (Join-Path $SourceRoot "data") -DestinationRoot $dataRoot
            if ($japaneseData) {
                Set-SetupProgress "packs" 0.3
                & (Join-Path $SourceRoot "scripts\install-data-packs.ps1") -SourceRoot $japaneseData -DestinationRoot $dataRoot
            }
            Set-SetupProgress "packs" 0.9
            Grant-AppContainerRead $dataRoot
            Set-SetupProgress "packs" 1
        }
    }

    # The administrator's part: the program in Program Files, registered.
    # Nothing here reads or writes the user's own folders.
    if ($doProgram) {
        # Staged first so a failure leaves the old installation alone: beside
        # the install folder in Program Files, where only administrators write.
        Set-SetupProgress "program" 0
        $stagingParent = if ($SkipRegistration) { [IO.Path]::GetTempPath() } else { Split-Path $installRoot -Parent }
        $stagingRoot = Join-Path $stagingParent ("TEKITO.staging-" + [guid]::NewGuid().ToString("N"))
        New-Item -ItemType Directory -Path $stagingRoot -Force | Out-Null
        foreach ($name in @("TEKITO.exe", "Tekito.Tsf.dll", "settings-ui", "uninstall.ps1", "TekitoUninstall.exe")) {
            $source = Join-Path $SourceRoot $name
            if (Test-Path -LiteralPath $source) { Copy-Item -LiteralPath $source $stagingRoot -Recurse }
        }
        # Where this version's Japanese data is, for Settings to add Japanese
        # later when it is installed without it.
        if ($packageManifest -and ($packageManifest.PSObject.Properties.Name -contains "japanese_data")) {
            $info = $packageManifest.japanese_data
            [ordered]@{
                url = [string]$info.url
                sha256 = [string]$info.sha256
                size = [int64]$info.size
                packs = (@($info.packs) -join ",")
            } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $stagingRoot "japanese-data.json") -Encoding UTF8
        }

        Get-Process -Name TEKITO, TekitoAI -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
        # Save a rollback copy of the existing working installation before
        # replacing it so a mid-update failure restores the previous version.
        if ($hadExistingInstall -and (Test-Path -LiteralPath $installRoot)) {
            $backupRoot = Join-Path $stagingParent ("TEKITO.rollback-" + [guid]::NewGuid().ToString("N"))
            New-Item -ItemType Directory -Path $backupRoot -Force | Out-Null
            foreach ($entry in @(Get-ChildItem -LiteralPath $installRoot -Force | Where-Object { $_.Name -notlike "*.old-*" })) {
                Copy-Item -LiteralPath $entry.FullName -Destination $backupRoot -Recurse -Force -ErrorAction SilentlyContinue
            }
        }
        # The previous version here is only replaced: registering the new DLL
        # points the input method at it (the old one is never loaded to undo it).
        Remove-InstalledFiles $installRoot
        New-Item -ItemType Directory -Path $installRoot -Force | Out-Null
        if (-not $SkipRegistration) { Protect-InstallFolder $installRoot }
        Set-SetupProgress "program" 0.4
        Copy-Item -Path (Join-Path $stagingRoot "*") -Destination $installRoot -Recurse -Force
        Grant-AppContainerRead $installRoot
        Set-SetupProgress "program" 0.8

        if (-not $SkipRegistration) {
            $code = Invoke-Regsvr32 @('/s', $installedDll)
            if ($code -ne 0) { throw "Registering the input method failed (regsvr32 returned $code)." }
            $registeredNewDll = $true
        }
        [ordered]@{
            product = "TEKITO"
            version = if ($packageManifest) { [string]$packageManifest.version } else { "unknown" }
            installed_at = [DateTime]::UtcNow.ToString("o")
            install_root = $installRoot
            tsf_dll = $installedDll
            japanese = [bool]$Japanese
            keep_english_profile = [bool]$KeepEnglishProfile
        } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $installRoot "install-manifest.json") -Encoding UTF8
    }

    # The user's part, last: the keyboard list, the Start menu, Installed
    # apps and the AI model, for the user who uses TEKITO.
    if ($doFinish) {
        Set-SetupProgress "finish" 0
        if (-not $msImeWasAbsent -and (Test-Path -LiteralPath $msImeMarker)) {
            $msImeWasAbsent = $true
        }
        Remove-Item -LiteralPath $msImeMarker -Force -ErrorAction SilentlyContinue
        if (-not $enTipWasAbsent -and (Test-Path -LiteralPath $enTipMarker)) {
            $enTipWasAbsent = $true
        }
        Remove-Item -LiteralPath $enTipMarker -Force -ErrorAction SilentlyContinue
        if (-not $SkipRegistration) {
            # With Japanese, one TEKITO is enough: the Japanese one also types
            # English in Auto and Direct.
            $languages = Get-WinUserLanguageList
            $changed = $false
            if ($Japanese) {
                if (Add-InputMethodTip $languages "ja-JP" $japaneseTip) { $changed = $true }
            }
            if (-not $Japanese -or $KeepEnglishProfile) {
                if (Add-InputMethodTip $languages "en-US" $tip) { $changed = $true }
            } elseif (-not $PreserveProfiles -or $enTipWasAbsent) {
                Clear-TekitoInputMethodOverride @($tip)
                foreach ($language in $languages) {
                    if ($language.InputMethodTips -contains $tip) {
                        [void]$language.InputMethodTips.Remove($tip)
                        $changed = $true
                    }
                }
                Disable-EnglishLayoutOrTip $tip
            }
            # Preserve the user's choice if Microsoft Japanese IME was already
            # removed before updating and Windows re-added it during registration.
            if ($msImeWasAbsent -and $Japanese) {
                foreach ($language in $languages) {
                    if (($language.LanguageTag -ieq "ja" -or $language.LanguageTag -ieq "ja-JP") -and
                        ($language.InputMethodTips -contains $japaneseTip) -and
                        ($language.InputMethodTips -contains $msJapaneseImeTip)) {
                        [void]$language.InputMethodTips.Remove($msJapaneseImeTip)
                        $changed = $true
                    }
                }
            }
            if ($changed) { Set-WinUserLanguageList $languages -Force }
        }

        $shortcutPath = Join-Path $startMenu "TEKITO Settings.lnk"
        if ($StartMenuShortcut) {
            New-Item -ItemType Directory -Path $startMenu -Force | Out-Null
            $shortcut = (New-Object -ComObject WScript.Shell).CreateShortcut($shortcutPath)
            $shortcut.TargetPath = $installedApp
            $shortcut.Arguments = "--settings"
            $shortcut.WorkingDirectory = $installRoot
            $shortcut.IconLocation = "$installedApp,0"
            $shortcut.Save()
        } else {
            Remove-Item -LiteralPath $shortcutPath -Force -ErrorAction SilentlyContinue
        }

        # Optional encrypted database recovery (--restore-rescue) and settings
        # code migration (--apply-settings-code) run as the desktop user once
        # TEKITO.exe is installed.
        if ($RescueDbPath -and $RescueKeyPath -and $RescueCodeFile) {
            Write-Host "Restoring encrypted user data from recovery code"
            $rescueProc = Start-Process -FilePath $installedApp `
                -ArgumentList @("--restore-rescue", $RescueDbPath, $RescueKeyPath, $RescueCodeFile) -Wait -PassThru
            if ($rescueProc.ExitCode -ne 0) {
                Write-Host "Encrypted user data could not be restored ($($rescueProc.ExitCode))."
                $rescueFailed = $true
            }
        }
        if ($SettingsCodeFile) {
            Write-Host "Applying settings code"
            $codeProc = Start-Process -FilePath $installedApp `
                -ArgumentList @("--apply-settings-code", $SettingsCodeFile) -Wait -PassThru
            if ($codeProc.ExitCode -ne 0) {
                Write-Host "The settings code could not be applied ($($codeProc.ExitCode))."
                $settingsCodeFailed = $true
            }
        }

        # The AI model chosen: TEKITO.exe downloads it, with what runs it, and
        # turns it on. Not getting it does not stop the install.
        if ($AiModel -and $Japanese -and -not $SkipDataPacks) {
            Write-Host "Downloading the AI model ($AiModel)"
            Set-SetupProgress "ai" 0
            # TEKITO.exe tells setup how much of the model has come.
            if ($ProgressFile) { $env:TEKITO_PROGRESS_FILE = $ProgressFile }
            $ai = Start-Process -FilePath $installedApp -ArgumentList @("--install-ai", $AiModel) -Wait -PassThru
            Set-SetupProgress "finish" 0.9
            if ($ai.ExitCode -ne 0) {
                Write-Host "The AI model could not be installed ($($ai.ExitCode))."
                $aiFailed = $true
            }
        }

        # An uninstall's cleanup left for the next sign-in would delete this.
        $runOnce = "HKCU:\Software\Microsoft\Windows\CurrentVersion\RunOnce"
        Remove-ItemProperty -LiteralPath $runOnce -Name "TEKITO cleanup" -ErrorAction SilentlyContinue
        # Versions before 1.0.2 were installed in the user's own folder: that
        # copy goes at the next sign-in (apps may have its DLL loaded until then).
        $legacyRoot = [IO.Path]::GetFullPath((Join-Path $env:LOCALAPPDATA "Programs\TEKITO")).TrimEnd('\')
        if (-not $SkipRegistration -and $legacyRoot -ne $installRoot -and (Test-Path -LiteralPath $legacyRoot)) {
            New-Item -Path $runOnce -Force | Out-Null
            Set-ItemProperty -LiteralPath $runOnce -Name "TEKITO cleanup" -Value ('cmd.exe /d /c rd /s /q "{0}"' -f $legacyRoot)
        }
        # The desktop companion starts with Windows from where TEKITO is now;
        # restart it immediately when upgrading so it does not disappear until reboot.
        $run = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"
        if ((Get-ItemProperty -LiteralPath $run -Name "TEKITO Companion" -ErrorAction SilentlyContinue)) {
            Set-ItemProperty -LiteralPath $run -Name "TEKITO Companion" -Value ('"{0}" --companion' -f $installedApp)
            try { Start-Process -FilePath $installedApp -ArgumentList @("--companion") -WorkingDirectory $installRoot | Out-Null } catch { }
        }

        # Installed apps lists TEKITO, and uninstalls it with TekitoUninstall.exe.
        # Not being listed there does not stop the install.
        $installedUninstaller = Join-Path $installRoot "TekitoUninstall.exe"
        if (Test-Path -LiteralPath $installedUninstaller) { try {
            $bytes = 0
            foreach ($root in @($installRoot, $dataRoot)) {
                $files = @(Get-ChildItem -LiteralPath $root -File -Recurse -ErrorAction SilentlyContinue |
                    Where-Object { $_.Name -notlike "*.old-*" })
                if ($files.Count -gt 0) { $bytes += ($files | Measure-Object Length -Sum).Sum }
            }
            New-Item -Path $uninstallKey -Force | Out-Null
            $values = [ordered]@{
                DisplayName = "TEKITO"
                DisplayVersion = if ($packageManifest) { [string]$packageManifest.version } else { "" }
                Publisher = "Capitata"
                DisplayIcon = "$installedApp,0"
                InstallLocation = $installRoot
                UninstallString = ('"{0}" /uninstall' -f $installedUninstaller)
            }
            foreach ($name in $values.Keys) { Set-ItemProperty -LiteralPath $uninstallKey -Name $name -Value $values[$name] }
            foreach ($name in @("NoModify", "NoRepair")) {
                New-ItemProperty -LiteralPath $uninstallKey -Name $name -Value 1 -PropertyType DWord -Force | Out-Null
            }
            New-ItemProperty -LiteralPath $uninstallKey -Name EstimatedSize -Value ([int]($bytes / 1KB)) -PropertyType DWord -Force | Out-Null
        } catch { Write-Warning "TEKITO could not be listed in Installed apps: $($_.Exception.Message)" } }

        Write-Host "TEKITO is installed in $installRoot."
        Write-Host "Sign out and back in, or restart your apps, then pick TEKITO with Win+Space."
    }
}
catch {
    Write-Host "The install stopped: $($_.Exception.Message)"
    # Undo a first-time copy that was not registered. Once the new DLL is
    # registered it stays: the registration replaced the previous one (an
    # older install in the user's folder too), so undoing it would leave no
    # TEKITO at all.
    if ($doProgram -and -not $hadExistingInstall -and -not $registeredNewDll -and (Test-Path -LiteralPath $installRoot)) {
        Remove-InstalledFiles $installRoot
    } elseif ($doProgram -and $hadExistingInstall -and -not $registeredNewDll -and $backupRoot -and (Test-Path -LiteralPath $backupRoot)) {
        Write-Host "Rolling back to the previous TEKITO installation..."
        try {
            Remove-InstalledFiles $installRoot
            New-Item -ItemType Directory -Path $installRoot -Force | Out-Null
            if (-not $SkipRegistration) { Protect-InstallFolder $installRoot }
            Copy-Item -Path (Join-Path $backupRoot "*") -Destination $installRoot -Recurse -Force
            Grant-AppContainerRead $installRoot
            if (-not $SkipRegistration -and (Test-Path -LiteralPath $installedDll -PathType Leaf)) {
                [void](Invoke-Regsvr32 @('/s', $installedDll))
            }
            Write-Host "Rollback complete."
        } catch {
            Write-Host "Rollback could not complete: $($_.Exception.Message)"
        }
    }
    throw
}
finally {
    if ($stagingRoot -and (Test-Path -LiteralPath $stagingRoot)) { Remove-InstalledFiles $stagingRoot }
    if ($backupRoot -and (Test-Path -LiteralPath $backupRoot)) { Remove-InstalledFiles $backupRoot }
    if ($japaneseData) { Remove-InstalledFiles (Split-Path $japaneseData -Parent) }
    try { Stop-Transcript | Out-Null } catch { }
}
if ($rescueFailed) { exit 32 }
if ($settingsCodeFailed) { exit 31 }
if ($aiFailed) { exit 30 }
exit 0
