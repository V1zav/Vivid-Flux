# PROFESSIONAL NOTE: Voxel Migration Helper
# Converts old 2D heightmap saves to 3D voxel deltas automatically
# Run this once when upgrading from heightmap to voxel terrain

extends Node

## Migrate old heightmap saves to voxel deltas
## Call this once after upgrading to voxel terrain system
static func migrate_if_needed(save_system: VividWorldSaveSystem, seed: int, biome_data: VividBiomeData) -> bool:
	if not save_system.has_old_heightmap_saves(seed):
		print("[MIGRATION] No old heightmap saves found for seed ", seed)
		return true
	
	print("[MIGRATION] Found old heightmap saves, starting migration...")
	var success: bool = save_system.migrate_old_heightmap_saves(seed, biome_data)
	
	if success:
		print("[MIGRATION] Migration completed successfully!")
		# Clean up old chunk files after successful migration
		_cleanup_old_chunks(save_system, seed)
	else:
		printerr("[MIGRATION] Migration FAILED!")
	
	return success

## Clean up old 2D chunk files after migration
static func _cleanup_old_chunks(save_system: VividWorldSaveSystem, seed: int) -> void:
	var chunks_dir := save_system.get_chunks_dir(seed)
	var dir := DirAccess.open(chunks_dir)
	
	if dir == null:
		return
	
	dir.list_dir_begin()
	var file_name := dir.get_next()
	
	var cleaned := 0
	while file_name != "":
		if not dir.current_is_dir() and file_name.ends_with(".bin") and not file_name.contains("_voxel"):
			var full_path := chunks_dir + file_name
			var backup_path := full_path + ".old_backup"
			
			# Rename to .old_backup instead of deleting (safer)
			dir.rename(full_path, backup_path)
			cleaned += 1
		
		file_name = dir.get_next()
	
	dir.list_dir_end()
	
	if cleaned > 0:
		print("[MIGRATION] Renamed ", cleaned, " old chunk files to .old_backup")

## Check if migration is needed for a world
static func needs_migration(save_system: VividWorldSaveSystem, seed: int) -> bool:
	return save_system.has_old_heightmap_saves(seed)


func _on_vivid_terrain_manager_visibility_changed() -> void:
	pass # Replace with function body.
