#!/usr/bin/env pwsh
<#
================================================================================
  release.ps1 — Vivid Flux Release Script
================================================================================
  Автоматизирует процесс релиза:
    1. Проверяет git-состояние
    2. Запрашивает описание изменений
    3. Делает git add, commit, tag
    4. Пушит ветку и тег
    5. Выводит ссылки на GitHub

  Использование:
    ./release.ps1 0.14
    ./release.ps1 0.14 -Force
================================================================================
#>

param(
    [Parameter(Mandatory=$true, Position=0)]
    [string]$Version,

    [switch]$Force
)

$ErrorActionPreference = "Stop"

# ==============================================================================
# Конфигурация
# ==============================================================================
$Branch = "pre-alpha"
$TagPrefix = "pre-alpha-"
$RepoUrl = "https://github.com/V1zav/Vivid-Flux"

# ==============================================================================
# Функции
# ==============================================================================

function Write-Step([string]$Msg) {
    Write-Host "`n>>> $Msg" -ForegroundColor Cyan
}

function Write-Ok([string]$Msg) {
    Write-Host "    OK: $Msg" -ForegroundColor Green
}

function Write-Warn([string]$Msg) {
    Write-Host "    WARN: $Msg" -ForegroundColor Yellow
}

function Write-Err([string]$Msg) {
    Write-Host "    ERROR: $Msg" -ForegroundColor Red
}

# ==============================================================================
# Шаг 1: Проверки
# ==============================================================================
Write-Step "Проверка окружения"

# Проверяем git
if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
    Write-Err "git не найден в PATH"
    exit 1
}
Write-Ok "git найден"

# Проверяем что мы в корне проекта
if (-not (Test-Path ".git")) {
    Write-Err "Запустите скрипт из корня репозитория (папка с .git)"
    exit 1
}
Write-Ok "Репозиторий найден"

# Проверяем текущую ветку
$currentBranch = git rev-parse --abbrev-ref HEAD
if ($currentBranch -ne $Branch) {
    Write-Warn "Текущая ветка: $currentBranch (ожидается $Branch)"
    if (-not $Force) {
        $answer = Read-Host "Переключиться на $Branch? (y/n)"
        if ($answer -eq "y") {
            git checkout $Branch
            if ($LASTEXITCODE -ne 0) {
                Write-Err "Не удалось переключиться на $Branch"
                exit 1
            }
            Write-Ok "Переключились на $Branch"
        } else {
            Write-Err "Отменено пользователем"
            exit 1
        }
    } else {
        git checkout $Branch
        if ($LASTEXITCODE -ne 0) {
            Write-Err "Не удалось переключиться на $Branch"
            exit 1
        }
        Write-Ok "Переключились на $Branch (--force)"
    }
}
Write-Ok "Ветка: $Branch"

# Проверяем что тег ещё не существует
$tagName = "$TagPrefix$Version"
$existingTag = git tag -l $tagName
if ($existingTag) {
    Write-Err "Тег '$tagName' уже существует!"
    Write-Host "    Используйте другой номер версии или удалите тег: git tag -d $tagName"
    exit 1
}
Write-Ok "Тег '$tagName' свободен"

# Проверяем что нет uncommitted changes (кроме тех что сейчас добавим)
$status = git status --porcelain
if ($status) {
    Write-Ok "Найдены изменения для коммита"
} else {
    Write-Warn "Нет изменений для коммита"
    $answer = Read-Host "Продолжить с пустым коммитом? (y/n)"
    if ($answer -ne "y") {
        Write-Host "Отменено."
        exit 0
    }
}

# ==============================================================================
# Шаг 2: Описание изменений
# ==============================================================================
Write-Step "Описание изменений"

Write-Host "Текущие изменения:" -ForegroundColor Gray
git status --short

Write-Host ""
$commitMsg = Read-Host "Краткое описание изменений (после 'pre-alpha-$Version: ')"

if ([string]::IsNullOrWhiteSpace($commitMsg)) {
    $commitMsg = "release $Version"
    Write-Warn "Используется сообщение по умолчанию: '$commitMsg'"
}

$fullCommitMsg = "pre-alpha-$($Version): $commitMsg"

# ==============================================================================
# Шаг 3: git add + commit
# ==============================================================================
Write-Step "git add ."
git add .
if ($LASTEXITCODE -ne 0) {
    Write-Err "git add failed"
    exit 1
}
Write-Ok "Файлы добавлены"

Write-Step "git commit"
Write-Host "    Сообщение: $fullCommitMsg" -ForegroundColor Gray

git commit -m $fullCommitMsg
if ($LASTEXITCODE -ne 0) {
    Write-Err "git commit failed (возможно нет изменений?)"
    exit 1
}
Write-Ok "Коммит создан"

# Получаем хеш коммита
$commitHash = git rev-parse --short HEAD
Write-Ok "Хеш: $commitHash"

# ==============================================================================
# Шаг 4: Создание тега
# ==============================================================================
Write-Step "git tag"
$tagMsg = "Pre-Alpha $Version — Vivid Flux GDExtension"

git tag -a $tagName -m $tagMsg
if ($LASTEXITCODE -ne 0) {
    Write-Err "git tag failed"
    exit 1
}
Write-Ok "Тег '$tagName' создан"

# ==============================================================================
# Шаг 5: Push ветки
# ==============================================================================
Write-Step "git push origin $Branch"

git push origin $Branch
if ($LASTEXITCODE -ne 0) {
    Write-Warn "Push ветки не удался"
    
    if (-not $Force) {
        $answer = Read-Host "Попробовать с --force-with-lease? (y/n)"
        if ($answer -eq "y") {
            git push --force-with-lease origin $Branch
            if ($LASTEXITCODE -ne 0) {
                Write-Err "Push с --force-with-lease тоже не удался"
                exit 1
            }
            Write-Ok "Ветка запушена (--force-with-lease)"
        } else {
            Write-Err "Push отменён. Тег тоже не запушен."
            Write-Host "    Для ручного push: git push origin $Branch"
            exit 1
        }
    } else {
        git push --force-with-lease origin $Branch
        if ($LASTEXITCODE -ne 0) {
            Write-Err "Push с --force-with-lease тоже не удался"
            exit 1
        }
        Write-Ok "Ветка запушена (--force-with-lease, --force)"
    }
} else {
    Write-Ok "Ветка запушена"
}

# ==============================================================================
# Шаг 6: Push тега
# ==============================================================================
Write-Step "git push origin $tagName"

git push origin $tagName
if ($LASTEXITCODE -ne 0) {
    Write-Err "Push тега не удался"
    Write-Host "    Для ручного push: git push origin $tagName"
    exit 1
}
Write-Ok "Тег запушен"

# ==============================================================================
# Шаг 7: Ссылки
# ==============================================================================
Write-Host ""
Write-Host "================================================================================" -ForegroundColor Green
Write-Host "  RELEASE $tagName COMPLETE" -ForegroundColor Green
Write-Host "================================================================================" -ForegroundColor Green
Write-Host ""
Write-Host "  Commit:  $RepoUrl/commit/$commitHash" -ForegroundColor Cyan
Write-Host "  Branch:  $RepoUrl/tree/$Branch" -ForegroundColor Cyan
Write-Host "  Tag:     $RepoUrl/releases/tag/$tagName" -ForegroundColor Cyan
Write-Host ""
Write-Host "  GitHub Releases:  $RepoUrl/releases" -ForegroundColor Cyan
Write-Host ""