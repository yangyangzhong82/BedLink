add_rules("mode.debug", "mode.release")
add_rules("plugin.compile_commands.autoupdate", {outputdir = "."})

add_repositories("levimc-repo https://github.com/LiteLDev/xmake-repo.git")

-- add_requires("levilamina x.x.x") for a specific version
-- add_requires("levilamina develop") to use develop version
-- please note that you should add bdslibrary yourself if using dev version
if is_config("target_type", "server") then
    add_requires("levilamina", {configs = {target_type = "server"}})
else
    add_requires("levilamina 26.60.14", {configs = {target_type = "client"}})
end

add_requires("levibuildscript")

if not has_config("vs_runtime") then
    set_runtimes("MD")
end

-- BedLink 仅支持客户端，默认 client；保留 server 选项仅用于对照头文件。
option("target_type")
    set_default("client")
    set_showmenu(true)
    set_values("server", "client")
option_end()

target("bedlink-server")
    set_kind("phony")
    set_default(false)
    on_build(function ()
        import("lib.detect.find_tool")
        local project_dir = os.projectdir()
        local local_go = path.join(project_dir, "build", "bedlink-go", "go", "bin", "go.exe")
        local go = find_tool("go")
        local go_program = go and go.program or (os.isfile(local_go) and local_go)
        assert(go_program, "Go 1.24 or newer is required to build bedlink-server")
        local bin_dir = path.join(project_dir, "bin")
        local output = path.join(bin_dir, "bedlink-server.exe")
        os.mkdir(bin_dir)
        print("Building " .. output)
        os.vrunv(go_program, {"build", "-o", output, "./cmd/bedlink-server"}, {
            curdir = path.join(project_dir, "server"),
            envs = {CGO_ENABLED = "0", GOOS = "windows", GOARCH = "amd64"}
        })
    end)

target("BedLink")
    add_deps("bedlink-server")
    add_rules("@levibuildscript/linkrule")
    add_rules("@levibuildscript/modpacker")
    if is_plat("windows") then
        add_defines("NOMINMAX", "UNICODE", "_HAS_CXX23=1")
        set_exceptions("none") -- To avoid conflicts with /EHa.
        add_cxflags( "/EHa", "/utf-8", "/W4", "/w44265", "/w44289", "/w44296", "/w45263", "/w44738", "/w45204")
        add_cxflags(
            "/EHs",
            "-Wno-microsoft-cast",
            "-Wno-invalid-offsetof",
            "-Wno-c++2b-extensions",
            "-Wno-microsoft-include",
            "-Wno-overloaded-virtual",
            "-Wno-ignored-qualifiers",
            "-Wno-missing-field-initializers",
            "-Wno-potentially-evaluated-expression",
            "-Wno-pragma-system-header-outside-header",
            {tools = {"clang_cl"}}
        )
        set_toolchains("clang-cl")
        -- windowsapp: Windows 异步 WebSocket；d3d11/d3d12/dxgi: Phase 2 大厅 Overlay 渲染
        add_syslinks("windowsapp", "user32", "d3d11", "d3d12", "dxgi")
    end
    add_packages("levilamina")

    set_kind("shared")
    set_languages("c++20")
    set_symbols("debug")
    add_headerfiles("src/**.h")
    add_files("src/**.cpp")
    add_files("src/ui/LobbySettings.rc")
    before_build(function (target)
        os.execv("node", {"scripts/oreui-runtime-check.cjs", "page"})
        -- xmake 不跟踪 RCDATA 引用的脚本，脚本更新时让对应的资源编译缓存失效。
        local page = io.readfile("src/ui/LobbyPage.js", {encoding = "binary"})
        local resource = target:objectfile("src/ui/LobbySettings.rc")
        if os.isfile(resource) and not io.readfile(resource, {encoding = "binary"}):find(page, 1, true) then
            os.tryrm(target:dependfile(resource))
        end
    end)
    add_includedirs("src")
    if is_config("target_type", "server") then
        add_defines("LL_PLAT_S")
    --  add_includedirs("src-server")
    --  add_files("src-server/**.cpp")
    else
        add_defines("LL_PLAT_C")
    --  add_includedirs("src-client")
    --  add_files("src-client/**.cpp")
    end
    after_build(function (target)
        local page = io.readfile("src/ui/LobbyPage.js", {encoding = "binary"})
        assert(io.readfile(target:targetfile(), {encoding = "binary"}):find(page, 1, true),
               "BedLink.dll does not contain the current LobbyPage.js")
        print("OreUI LobbyPage.js embedded in BedLink.dll matches source")
        local output_dir = path.join(os.projectdir(), "bin", target:name())
        os.mkdir(output_dir)
        os.cp(path.join(os.projectdir(), "config.jsonc"), path.join(output_dir, "config.jsonc"))

        local lang_src = path.join(os.projectdir(), "lang")
        local lang_dst = path.join(output_dir, "lang")
        if os.isdir(lang_src) then
            os.mkdir(lang_dst)
            os.cp(path.join(lang_src, "*"), lang_dst)
            print("Copied lang folder to " .. lang_dst)
        end
    end)
