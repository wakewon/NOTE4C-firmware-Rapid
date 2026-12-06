# gzip_page_embed(<target> <name> <source>...)
#
# Builds <name>.html.gz from the sources (see gzip_web_page.py) and links it
# into <target> as _binary_<name>_html_gz_start/_end, for gzip_page::Send().
# DEPENDS names every source and, for .inc files, every sibling .inc they may
# #include, so editing a shared fragment rebuilds each page that uses it.
function(gzip_page_embed target name)
    set(tool "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/gzip_web_page.py")
    idf_build_get_property(python PYTHON)
    set(output "${CMAKE_CURRENT_BINARY_DIR}/${name}.html.gz")
    set(sources)
    set(depends "${tool}")
    foreach(source IN LISTS ARGN)
        get_filename_component(source "${source}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
        list(APPEND sources "${source}")
        list(APPEND depends "${source}")
        if(source MATCHES "\\.inc$")
            get_filename_component(source_dir "${source}" DIRECTORY)
            file(GLOB siblings CONFIGURE_DEPENDS "${source_dir}/*.inc")
            list(APPEND depends ${siblings})
        endif()
    endforeach()
    list(REMOVE_DUPLICATES depends)
    add_custom_command(OUTPUT "${output}"
        COMMAND "${python}" "${tool}" "${output}" ${sources}
        DEPENDS ${depends}
        COMMENT "Compressing web page ${name}"
        VERBATIM)
    target_add_binary_data(${target} "${output}" BINARY)
endfunction()
