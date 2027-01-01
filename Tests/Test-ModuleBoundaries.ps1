#Requires -Version 7.0
<#
.SYNOPSIS
只读核对 UE 5.9 的三份 UBT 模块清单和插件源码，不替代编译或 DLL 导出检查。
.DESCRIPTION
对同一工程分别运行 UnrealBuildTool -Mode=JsonExport <Target> Win64 <Configuration>
-Project="<工程.uproject>" -OutputFile="<独立文件.json>"。依次使用 <工程名>Editor Development、
<工程名> Development、<工程名> Shipping。JsonExport 不含 TargetType，按工程名核对目标。
.EXAMPLE
pwsh -File ./Tests/Test-ModuleBoundaries.ps1 -EditorDevelopmentJson editor.json -GameDevelopmentJson dev.json -GameShippingJson shipping.json
#>
param(
    [Parameter(Mandatory)][string]$EditorDevelopmentJson,
    [Parameter(Mandatory)][string]$GameDevelopmentJson,
    [Parameter(Mandatory)][string]$GameShippingJson
)

$ErrorActionPreference = 'Stop'
$editorUI = '^(HotUpdateEditor\w*|UnrealEd|Editor\w*|\w+Editor|Slate\w*|UMG\w*|Widgets?|SWidget|ToolWidgets|' +
            'ToolMenus?\w*|ContentBrowser\w*|MainFrame|WorkspaceMenuStructure|AppFramework)$'

function Read-Target($Path, $Kind, $Config) {
    $report = Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json -AsHashtable -NoEnumerate
    if ($report -isnot [hashtable]) { throw '需要 UBT JsonExport 对象。' }
    foreach ($field in 'ProjectFile', 'Name', 'Configuration', 'Platform') {
        if ($report[$field] -isnot [string] -or [string]::IsNullOrWhiteSpace($report[$field])) {
            throw "缺少有效的 $field。"
        }
    }
    $project = [IO.Path]::GetFileNameWithoutExtension($report.ProjectFile.Replace('\', '/'))
    $target = if ($Kind -eq 'Editor') { "${project}Editor" } else { $project }
    if (!$project -or $report.ProjectFile -notlike '*.uproject' -or $report.Name -cne $target -or
        $report.Configuration -cne $Config -or ($report.ContainsKey('TargetType') -and $report.TargetType -cne $Kind)) {
        throw "预期 $Kind 目标 $target $Config，实际 $($report.Name) $($report.Configuration) $($report.TargetType)。"
    }

    $modules = $report.Modules
    if ($modules -isnot [hashtable] -or $report.Binaries -isnot [array] -or !$report.Binaries.Count) {
        throw '需要全局 Modules 对象及非空 Binaries 数组。'
    }
    foreach ($entry in $modules.GetEnumerator()) {
        if ($entry.Value -isnot [hashtable] -or $entry.Value.Name -isnot [string] -or $entry.Value.Name -cne $entry.Key) {
            throw "Modules.$($entry.Key) 缺少同名模块记录。"
        }
    }
    foreach ($binary in $report.Binaries) {
        if ($binary.Modules -isnot [array]) { throw 'Binaries 中缺少 Modules 数组。' }
    }
    $linked = $report.Binaries.Modules
    $required = @($project, 'HotUpdate')
    if ($Kind -eq 'Editor') {
        $required += 'HotUpdateCore', 'HotUpdateEditor'
    } else {
        foreach ($name in 'HotUpdateCore', 'HotUpdateEditor') {
            if ($modules.Keys -contains $name -or $linked -contains $name) {
                throw "游戏目标 Modules 或 Binaries 中出现了 $name。"
            }
        }
    }

    foreach ($name in $required) {
        $module = $modules[$name]
        if ($module.Type -isnot [string] -or $module.Type -cne 'CPlusPlus' -or $linked -cnotcontains $name) {
            throw "Modules 中缺少有效的 CPlusPlus 模块 $name，或 Binaries 未包含该模块。"
        }
        if ($name -eq $project) { continue }
        foreach ($field in 'PublicDependencyModules', 'PrivateDependencyModules', 'PublicIncludePathModules',
                 'PrivateIncludePathModules', 'DynamicallyLoadedModules', 'CircularlyReferencedModules', 'ForceIncludeModules') {
            if ($module[$field] -isnot [array]) { throw "$name.$field 缺失或不是数组。" }
            foreach ($dep in $module[$field]) {
                if ($dep -isnot [string] -or [string]::IsNullOrWhiteSpace($dep)) { throw "$name.$field 含无效模块名。" }
                if (($name -eq 'HotUpdate' -and $dep -in 'HotUpdateCore', 'HotUpdateEditor') -or
                    ($name -eq 'HotUpdateCore' -and $dep -match $editorUI)) {
                    throw "禁止依赖：$name.$field -> $dep。"
                }
            }
        }
        if (!$module.PublicDependencyModules.Count -and !$module.PrivateDependencyModules.Count) {
            throw "$name 的直接依赖清单为空。"
        }
    }
    if ($Kind -eq 'Editor') {
        $editor = $modules.HotUpdateEditor
        if ($editor.PrivateDependencyModules -notcontains 'HotUpdateCore' -or
            $editor.PublicDependencyModules -contains 'HotUpdateCore' -or $editor.PublicIncludePathModules -contains 'HotUpdateCore') {
            throw 'HotUpdateEditor 必须私有依赖 HotUpdateCore，不能公开它。'
        }
        if (($editor.PublicDependencyModules + $editor.PrivateDependencyModules) -notcontains 'HotUpdate') {
            throw 'HotUpdateEditor 必须直接依赖 HotUpdate。'
        }
    }
    return $report
}

function Test-CoreSource {
    $source = (Get-Item -LiteralPath (Join-Path $PSScriptRoot '../Source')).FullName
    $editorHeaders = (Get-ChildItem -LiteralPath "$source/HotUpdateEditor" -Recurse -File -Include *.h, *.hpp, *.inl).Name
    $declare = '\bDECLARE_LOG_CATEGORY_EXTERN\s*\(\s*LogHotUpdateCore\s*,'
    $define = '\bDEFINE_LOG_CATEGORY(?:_STATIC|_CLASS)?\s*\(\s*LogHotUpdateCore\b'
    $headers = $declarations = $definitions = $pathExports = 0
    foreach ($file in Get-ChildItem -LiteralPath $source -Recurse -File -Include *.h, *.hpp, *.inl, *.cpp) {
        $relative = [IO.Path]::GetRelativePath($source, $file.FullName).Replace('\', '/')
        $code = [IO.File]::ReadAllText($file.FullName) -replace '(?s)/\*.*?\*/|//[^\r\n]*', ' '
        $public = $relative -like 'HotUpdateCore/Public/*' -and $file.Extension -ne '.cpp'
        if ($public) {
            $headers++
            foreach ($include in [regex]::Matches($code, '(?m)^\s*#\s*include\s*["<]([^">]+)[">]')) {
                $path = $include.Groups[1].Value.Replace('\', '/')
                $parts = $path -split '[/.]'
                if ($parts -match '^(Private|Internal|UI|Framework|Styling)$' -or $parts -match $editorUI -or
                    $editorHeaders -contains [IO.Path]::GetFileName($path)) {
                    throw "$relative 禁止包含 $path。"
                }
            }
            $pathExports += [regex]::Matches($code, '\bclass\s+HOTUPDATECORE_API\s+FHotUpdateBuildPaths\s*\{').Count
        }
        if ($code -cmatch $declare) {
            if (!$public -or $code -cnotmatch "\bHOTUPDATECORE_API\s+$declare") {
                throw "$relative 中 LogHotUpdateCore 必须在 Core Public 头中以 HOTUPDATECORE_API 声明。"
            }
            $declarations += [regex]::Matches($code, $declare).Count
        }
        if ($code -cmatch $define) {
            if ($relative -notlike 'HotUpdateCore/Private/*.cpp' -or
                $code -cnotmatch '\bDEFINE_LOG_CATEGORY\s*\(\s*LogHotUpdateCore\s*\)') {
                throw "$relative 必须在 Core Private 实现中使用 DEFINE_LOG_CATEGORY(LogHotUpdateCore)。"
            }
            $definitions += [regex]::Matches($code, $define).Count
        }
    }
    if ($declarations -ne 1 -or $definitions -ne 1 -or $pathExports -ne 1) {
        throw "预期各 1 处：LogHotUpdateCore 声明 $declarations、定义 $definitions，FHotUpdateBuildPaths 的 HOTUPDATECORE_API 导出 $pathExports。"
    }
    "Core Public 头 $headers 个；LogHotUpdateCore 声明、定义及 FHotUpdateBuildPaths 导出标记检查通过。"
}

try {
    $path = '输入文件'
    $paths = (Resolve-Path -LiteralPath $EditorDevelopmentJson, $GameDevelopmentJson, $GameShippingJson).ProviderPath
    if (($paths | Sort-Object -Unique).Count -ne 3) { throw '请分别传入三个独立的 JsonExport 文件。' }
    $projectFile = $platform = $null
    foreach ($path in $paths) {
        $kind = if ($path -eq $paths[0]) { 'Editor' } else { 'Game' }
        $config = if ($path -eq $paths[2]) { 'Shipping' } else { 'Development' }
        $report = Read-Target $path $kind $config
        if ($projectFile -and ($report.ProjectFile -ne $projectFile -or $report.Platform -ne $platform)) {
            throw "三份报告必须来自同一工程和平台：$projectFile $platform。"
        }
        $projectFile = $report.ProjectFile
        $platform = $report.Platform
        "$($report.Name) $platform $config：全局 $($report.Modules.Count) 个模块，依赖检查通过。"
    }
    $path = 'Source'
    Test-CoreSource
} catch {
    [Console]::Error.WriteLine("模块边界检查失败 [$path]：$($_.Exception.Message)")
    exit 1
}
exit 0
