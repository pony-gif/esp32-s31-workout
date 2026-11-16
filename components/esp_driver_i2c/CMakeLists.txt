# [PROJECT PATCH 2026-11-14] 工程内覆盖 IDF 的 esp_driver_i2c 组件。
# 来源：ESP-IDF v6.2.0 / commit 383dda6c，components/esp_driver_i2c/
# 原因：i2c_master.c 的 s_i2c_transaction_start() 在 clear_bus 失败时
#       直接 return，跳过 atomic_store(status, IDLE)，导致 bus->status
#       永久卡在 TIMEOUT（详见 i2c_master.c 文件头 [PROJECT PATCH] 注释）。
# 改动：仅 i2c_master.c 两处（开关宏 + clear_bus 失败时的降级分支）。
# 开关：i2c_master.c 的 I2C_MASTER_FSM_FALLBACK，设 0 完全恢复 IDF 原行为；
#       也可在编译选项里 -DI2C_MASTER_FSM_FALLBACK=0。
# 回退：删除整个 components/esp_driver_i2c/ 目录即回到 IDF 自带组件。
# 同步：升级 IDF 后需重新复制组件文件并重新打这两处补丁。
# 注意：覆盖组件会与当前 IDF 版本绑定，升级时务必重新核对。

idf_build_get_property(target IDF_TARGET)

set(srcs)
set(include "include")

# I2C related source files
if(CONFIG_SOC_I2C_SUPPORTED)
    list(APPEND srcs
                     "i2c_master.c"
                     "i2c_common.c"
        )
    if(CONFIG_SOC_I2C_SUPPORT_SLAVE)
        list(APPEND srcs "i2c_slave.c")
    endif()

endif()

set(requires esp_hal_i2c)
if(${target} STREQUAL "linux")
    set(priv_requires esp_ringbuf)
else()
    set(priv_requires esp_driver_gpio esp_pm esp_ringbuf)
endif()

idf_component_register(SRCS ${srcs}
                    INCLUDE_DIRS ${include}
                    REQUIRES "${requires}"
                    PRIV_REQUIRES "${priv_requires}"
                    LDFRAGMENTS "linker.lf"
                    )

# 可选：不改源码即可关闭补丁（回到 IDF 原始行为）。
#   idf.py -DI2C_MASTER_FSM_FALLBACK=0 reconfigure build
# 该变量未定义时，由 i2c_master.c 里的 #ifndef 默认启用(1)。
if(DEFINED I2C_MASTER_FSM_FALLBACK)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
        I2C_MASTER_FSM_FALLBACK=${I2C_MASTER_FSM_FALLBACK})
endif()
