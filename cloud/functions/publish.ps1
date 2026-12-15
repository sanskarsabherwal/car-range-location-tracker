<#
File:        publish.ps1
Module:      cloud / deployment
Description: Publishes the Function App: copies the dashboard's files in (the app serves them,
             api.py) and uploads everything. Run it after any change to cloud/functions or
             dashboard. Needs `az login` first.
             -CopyOnly: only copy the files, for running on the laptop with `func start`.
Author(s):   Evan Sipple
Created:     2026-12-15
Revision:    0.1, 2026-12-15, first version
#>
param(
    [string]$App = "ghost-riders-func",
    [switch]$CopyOnly
)
$ErrorActionPreference = "Stop"

$dashboard = Join-Path $PSScriptRoot "..\..\dashboard"
$site = Join-Path $PSScriptRoot "site_files"
New-Item -ItemType Directory -Force $site | Out-Null
# The same files as PAGE_FILES in shared/api_logic.py
foreach ($name in "index.html", "account.js", "route.js") {
    Copy-Item (Join-Path $dashboard $name) $site -Force
}
Write-Host "Copied the dashboard into $site"
if ($CopyOnly) { return }

Push-Location $PSScriptRoot
try {
    func azure functionapp publish $App --python
    if ($LASTEXITCODE -ne 0) { throw "Publish failed" }
} finally {
    Pop-Location
}
