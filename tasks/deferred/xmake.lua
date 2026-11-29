target("deferred")
    set_kind("binary")
    set_target_layout("tasks/deferred")
    add_files("main.cpp", "App.cpp", "Decals.cpp", "RockModel.cpp", "../instancing/RockScatter.cpp")
    add_deps("wsi", "gui", "etna")
    add_packages("glfw", "glm", "imgui", "tinygltf", {public = false})
    add_deps("terrain", {inherit = false})
    local terrain_shaders = path.join(os.projectdir(), "build", "tasks", "terrain", "shaders")
    add_defines('TERRAIN_SHADERS_ROOT="' .. terrain_shaders:gsub("\\", "/") .. '/"')
    compile_shaders("shaders")

    before_build(function (target)
        import("lib.detect.find_tool")
        local validator = assert(find_tool("glslangValidator", {envs = target:pkgenvs()})
            or find_tool("glslang", {envs = target:pkgenvs()}), "glslang compiler not found")
        local source = path.join(target:scriptdir(), "../instancing/shaders/rocks.vert")
        local output_dir = path.join(target:targetdir(), "shaders")
        os.mkdir(output_dir)
        local output = path.join(output_dir, "rocks-invariant.vert.spv")
        local args = {"-V", "--preamble-text", "invariant gl_Position;", source, "-o", output,
                      "--depfile", output .. ".d"}
        if is_mode("debug") then
            table.insert(args, 1, "-g")
        end
        os.execv(validator.program, args)
    end)
target_end()

