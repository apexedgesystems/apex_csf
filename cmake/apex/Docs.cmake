# ==============================================================================
# apex/Docs.cmake - Documentation
# ==============================================================================
#
# `docs` writes one set of pages for each library and each README of the
# directories below, linked to each other, under build/<preset>/docs/index.html.
# `docs-check` does the same and fails when Doxygen warns. The settings are
# docs/Doxyfile; the theme's two style sheets come from its own repository.

include_guard(GLOBAL)

if (PROJECT_BUILD_DOCS)
  # doxygen-awesome-css theme (jothepro/doxygen-awesome-css), fetched where
  # Doxygen can run. Where it cannot, the calls below make no target and
  # toolkeeper says so once in the configure log.
  if (TOOLKEEPER_DOXYGEN_EXECUTABLE)
    include(FetchContent)
    fetchcontent_declare(
      doxygen_awesome_css
      GIT_REPOSITORY https://github.com/jothepro/doxygen-awesome-css.git
      GIT_TAG v2.3.4
      GIT_SHALLOW TRUE
    )
    fetchcontent_makeavailable(doxygen_awesome_css)
  endif ()

  set(_theme "${doxygen_awesome_css_SOURCE_DIR}/doxygen-awesome")
  set(_docs
      INPUT
      src
      apps
      demos
      cmake/apex
      mk
      PER
      README.md
      inc
      SET
      "HTML_EXTRA_STYLESHEET=${_theme}.css ${_theme}-sidebar-only.css"
  )
  toolkeeper_doxygen(docs ${_docs})
  toolkeeper_doxygen(
    docs-check
    ${_docs}
    OUTPUT docs
    WARNINGS_AS_ERRORS
  )
endif ()
