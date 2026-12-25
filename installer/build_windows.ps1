# Build one-file Windows installer: installer\dist\NBT-LiveData-Installer.exe
param([string]$Python = "python")
$ErrorActionPreference = 'Stop'
if (-not (Test-Path "$PSScriptRoot\payload\manifest.json")) {
    throw "payload missing: run python scripts\build_qnx.py first"
}
Push-Location $PSScriptRoot
try {
    & $Python -m PyInstaller --noconfirm --clean --onefile --windowed --name NBT-LiveData-Installer `
        --add-data "$PSScriptRoot\payload;payload" `
        --distpath dist --workpath build --specpath build "$PSScriptRoot\nbt_live_data_installer.py"
    if ($LASTEXITCODE -ne 0) { throw "PyInstaller failed" }
    Get-Item dist\NBT-LiveData-Installer.exe | Select-Object Name, Length
} finally {
    Pop-Location
}
