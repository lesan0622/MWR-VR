lz4 = {
	source = path.join(dependencies.basePath, "lz4/lib"),
}

function lz4.import()
	links {"lz4"}
	includedirs {lz4.source}
end

function lz4.project()
	project "lz4"
		kind "StaticLib"
		language "C"
		files {path.join(lz4.source, "lz4.c"), path.join(lz4.source, "lz4.h")}
end

table.insert(dependencies, lz4)
