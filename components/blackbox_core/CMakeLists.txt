# Component-only ESP-IDF registration for blackbox_core.
# This does not create an application, sdkconfig or component-manager manifest.
idf_component_register(
    SRCS
        "blackbox_core.c"
        "vendor/lwrb/lwrb.c"
        "vendor/lwrb/lwrb_ex.c"
    INCLUDE_DIRS
        "include"
        "vendor/lwrb/include"
)

# Public headers name lwrb_t, so consumers need C11 (or newer) as well.
target_compile_features(${COMPONENT_LIB} PUBLIC c_std_11)
