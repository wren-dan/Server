CMAKE_MINIMUM_REQUIRED(VERSION 3.12)

# HEROIC_PHASE6: read-only equipment catalog analysis and enrollment planning.
# Operator tool; never part of zone/world latency paths and never writes to
# the database (all statements are SELECTs).

SET(item_tier_planner_sources
	main.cpp
)

ADD_EXECUTABLE(item_tier_planner ${item_tier_planner_sources})

INSTALL(TARGETS item_tier_planner RUNTIME DESTINATION ${CMAKE_INSTALL_PREFIX}/bin)

TARGET_LINK_LIBRARIES(item_tier_planner ${SERVER_LIBS})

SET(EXECUTABLE_OUTPUT_PATH ${PROJECT_BINARY_DIR}/bin)