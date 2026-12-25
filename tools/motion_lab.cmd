@echo off
rem The workshop of motions: any clip on any character, chains with the transitions of the game (docs/tech/MOTION_LAB.md)
set GODOT=%~dp0..\..\Godot_v4.6.1-stable_mono_win64\Godot_v4.6.1-stable_mono_win64.exe
start "" "%GODOT%" --path "%~dp0..\game" --resolution 1600x900 res://tools/motion_lab/motion_lab.tscn
