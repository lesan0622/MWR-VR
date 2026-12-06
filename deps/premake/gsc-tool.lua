gsc_tool = {
	source = path.join(dependencies.basePath, "gsc-tool"),
}

function gsc_tool.import()
	links {"xsk-gsc-h1-catalog"}
	gsc_tool.includes()
end

function gsc_tool.includes()
	includedirs {path.join(gsc_tool.source, "include")}
end

function gsc_tool.project()
	-- H1 PC only. Stock campaigns use the catalogs directly. GFL also
	-- compiles the loose campaign sources shipped with the original mod.
	project "xsk-gsc-h1-catalog"
		kind "StaticLib"
		language "C++"
		files {
			path.join(gsc_tool.source, "src/gsc/*.cpp"),
			path.join(gsc_tool.source, "src/gsc/common/*.cpp"),
			path.join(gsc_tool.source, "src/gsc/engine/h1.cpp"),
			path.join(gsc_tool.source, "src/gsc/engine/h1_*.cpp"),
			path.join(gsc_tool.source, "src/utils/reader.cpp"),
			path.join(gsc_tool.source, "src/utils/writer.cpp"),
			path.join(gsc_tool.source, "src/utils/string.cpp"),
		}
		gsc_tool.includes()
		filter "action:vs*"
			buildoptions {"/Zc:__cplusplus"}
		filter {"action:vs*", "configurations:Release"}
			disablewarnings {"4244"}
		filter {}
end

table.insert(dependencies, gsc_tool)
