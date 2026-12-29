cmake_minimum_required(VERSION 3.28)

string(REPLACE "|" ";" EMBED_ROOTS "${EMBED_ROOT}")
set(EMBED_FILES "")

foreach (EMBED_DIRECTORY IN LISTS EMBED_ROOTS)
    set(EMBED_PREFIX "")

    if (EMBED_DIRECTORY MATCHES "^([^=]+)=(.+)$")
        set(EMBED_PREFIX "${CMAKE_MATCH_1}/")
        set(EMBED_DIRECTORY "${CMAKE_MATCH_2}")
    endif ()

    file(GLOB_RECURSE EMBED_DIRECTORY_FILES RELATIVE "${EMBED_DIRECTORY}" "${EMBED_DIRECTORY}/*")

    foreach (EMBED_FILE IN LISTS EMBED_DIRECTORY_FILES)
        set("EMBED_PATH_${EMBED_PREFIX}${EMBED_FILE}" "${EMBED_DIRECTORY}/${EMBED_FILE}")
        list(APPEND EMBED_FILES "${EMBED_PREFIX}${EMBED_FILE}")
    endforeach ()
endforeach ()

list(REMOVE_DUPLICATES EMBED_FILES)
list(SORT EMBED_FILES)

set(EMBED_ARRAYS "")
set(EMBED_ENTRIES "")
set(EMBED_INDEX 0)

foreach (EMBED_FILE IN LISTS EMBED_FILES)
    file(READ "${EMBED_PATH_${EMBED_FILE}}" EMBED_HEX HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," EMBED_BYTES "${EMBED_HEX}")
    string(LENGTH "${EMBED_HEX}" EMBED_HEX_LENGTH)
    math(EXPR EMBED_SIZE "${EMBED_HEX_LENGTH} / 2")

    string(APPEND EMBED_ARRAYS "\tconstexpr unsigned char file${EMBED_INDEX}[] = { ${EMBED_BYTES} 0x00 };\n")
    string(APPEND EMBED_ENTRIES "\t\t\t{ \"${EMBED_FILE}\", std::string_view(reinterpret_cast<const char*>(file${EMBED_INDEX}), ${EMBED_SIZE}) },\n")

    math(EXPR EMBED_INDEX "${EMBED_INDEX} + 1")
endforeach ()

file(CONFIGURE OUTPUT "${EMBED_OUTPUT}.tmp" @ONLY CONTENT "#include \"${EMBED_HEADER}\"

namespace
{
@EMBED_ARRAYS@}

namespace ${EMBED_NAMESPACE}
{
	std::span<const File> Files()
	{
		static const File files[] = {
@EMBED_ENTRIES@		};

		return files;
	}
}
")

file(COPY_FILE "${EMBED_OUTPUT}.tmp" "${EMBED_OUTPUT}" ONLY_IF_DIFFERENT)
file(REMOVE "${EMBED_OUTPUT}.tmp")
