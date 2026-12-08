idf_component_register(
    SRCS "ma_extract.c"
         "local_pricing.c"
         "pricing.c"
         "receipt.c"
    INCLUDE_DIRS "include"
    REQUIRES "json" "cmd_parser" "common" "nvs_flash" "printer_uart"
)
