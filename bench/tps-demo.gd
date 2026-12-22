## A benchmark run of Godot's Third Person Shooter demo
## (github.com/godotengine/tps-demo): moves a camera along the demo's
## walkways, once to load everything and once to measure, prints the frame
## rate of the second pass and quits. In the demo's directory:
##
##   Godot_v4.8-stable_win64.exe --path . --script <this file>
##       --rendering-driver d3d12 --audio-driver Dummy
##       --windowed --resolution 1600x900 [-- --shots <dir>]
##
## With --rendering-method gl_compatibility --rendering-driver opengl3_angle
## the demo draws with D3D11, through ANGLE, and with fewer effects.
##
## The first pass lasts at least 12 s, the second one 20 s at every frame rate.
## The settings are high ones without vsync and frame limit, and the scene is
## drawn at twice the window's width and height, 3200x1800. With D3D12 the GPU
## then limits the frame rate; through ANGLE it need not.
## There is no player, so the enemies stand still. A frame moves the camera of
## the first pass by 0.1 s at most, so the pass lasts longer when shaders
## compile, and still shows the whole way.
##
## --shots checks a start: passes of 10 s, and eight pictures of the second one
## in an existing directory.
extends SceneTree

const EYE := 1.0

# The demo's light probes, which stand along its walkways.
const PATH: Array[Vector3] = [
	Vector3(62.5, 0.5, 76.6), Vector3(47.1, 0.5, 85.3), Vector3(38.8, 0.5, 91.5),
	Vector3(28.1, -1.7, 93.7), Vector3(26.8, -4.0, 81.6), Vector3(46.6, -4.0, 70.0),
	Vector3(59.5, -4.0, 61.0), Vector3(71.0, -4.0, 49.0), Vector3(79.9, -4.0, 33.9),
	Vector3(75.3, -4.0, 23.7), Vector3(60.9, -4.0, 18.9), Vector3(45.7, -4.0, 13.9),
	Vector3(27.1, -4.0, 8.4), Vector3(21.4, -4.0, 6.9),
]

var camera := Camera3D.new()
var curve := Curve3D.new()
var frames := PackedFloat64Array()
var shots := ""
var loading := 12.0
var seconds := 20.0
var shot := 0
var start := 0
var loaded := 0.0
var last := 0


func _initialize() -> void:
	var args := OS.get_cmdline_user_args()
	if args.size() == 2 and args[0] == "--shots":
		shots = args[1]
		loading = 10.0
		seconds = 10.0
	for i in PATH.size():
		var tangent := (PATH[mini(i + 1, PATH.size() - 1)] - PATH[maxi(i - 1, 0)]) / 6.0
		curve.add_point(PATH[i] + Vector3.UP * EYE, -tangent, tangent)
	_begin.call_deferred()


func _begin() -> void:
	# That renderer has no TAA.
	var compatibility := RenderingServer.get_current_rendering_method() == "gl_compatibility"
	var config: ConfigFile = root.get_node("Settings").config_file
	config.set_value("video", "display_mode", Window.MODE_WINDOWED)
	config.set_value("video", "vsync", DisplayServer.VSYNC_DISABLED)
	config.set_value("video", "max_fps", 0)
	config.set_value("video", "resolution_scale", 2.0)
	config.set_value("video", "scale_filter", Viewport.SCALING_3D_MODE_BILINEAR)
	config.set_value("rendering", "taa", not compatibility)
	config.set_value("rendering", "msaa", Viewport.MSAA_4X if compatibility else Viewport.MSAA_DISABLED)
	config.set_value("rendering", "gi_type", 0) # SDFGI
	config.set_value("rendering", "gi_quality", 2) # High
	config.set_value("rendering", "ssil_quality", RenderingServer.ENV_SSIL_QUALITY_HIGH)
	seed(1)
	var level: Node = load("res://level/level.tscn").instantiate()
	root.add_child(level)
	level.get_node("SpawnedNodes/1").queue_free()
	level.get_node("Debug").hide()
	root.add_child(camera)
	camera.far = 500.0
	camera.make_current()
	start = Time.get_ticks_usec()
	last = start


func _process(_delta: float) -> bool:
	if start == 0:
		return false
	var now := Time.get_ticks_usec()
	if loaded < loading:
		loaded += minf((now - last) / 1e6, 0.1)
		start = now - int(loaded * 1e6)
	var time := (now - start) / 1e6
	if time >= loading:
		if time - (now - last) / 1e6 >= loading:
			frames.append((now - last) / 1e3)
		if not shots.is_empty() and time >= loading + seconds * (shot + 0.5) / 8.0:
			root.get_texture().get_image().save_png("%s/%d.png" % [shots, shot])
			shot += 1
	last = now
	if time >= loading + seconds:
		_report()
		return true
	camera.make_current()
	var share := time / loading if time < loading else (time - loading) / seconds
	var way := share * curve.get_baked_length()
	var here := curve.sample_baked(way, true)
	var ahead := curve.sample_baked(minf(way + 4.0, curve.get_baked_length()), true)
	if here.distance_to(ahead) > 0.5:
		camera.look_at_from_position(here, ahead)
	return false


func _report() -> void:
	var total := 0.0
	for ms in frames:
		total += ms
	frames.sort()
	var slowest := frames.slice(frames.size() - maxi(frames.size() / 100, 1))
	var sum := 0.0
	for ms in slowest:
		sum += ms
	print("tps-demo: %s, %s, %s" % [
		RenderingServer.get_current_rendering_driver_name(),
		RenderingServer.get_video_adapter_name(), root.size])
	print("tps-demo: %d frames, average %.1f fps, slowest 1 %% %.1f fps" % [
		frames.size(), 1000.0 * frames.size() / total, 1000.0 * slowest.size() / sum])
