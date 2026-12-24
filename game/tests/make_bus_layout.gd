extends SceneTree
## Writes res://default_bus_layout.tres from the table in vivid_audio.cpp, keeping what is on the buses already.
## Run after a line is added there:  Godot_console.exe --headless --path . -s res://tests/make_bus_layout.gd -- settings=user://bus_layout.cfg
func _initialize() -> void:
	var player: Node = ClassDB.instantiate("VividPlayer")
	root.add_child(player)
	await process_frame
	for i in AudioServer.bus_count: # the layout is the mix at full volume, the settings turn it down
		AudioServer.set_bus_volume_db(i, 0.0)
		AudioServer.set_bus_mute(i, false)
	print(ResourceSaver.save(AudioServer.generate_bus_layout(), "res://default_bus_layout.tres"))
	quit()
