ccflags-y += -DNVT_NO_DISPLAY_NOTIFIER -Wno-undef
ccflags-y += -I$(srctree)/drivers/input/touchscreen/xiaomi

obj-m += nt36532.o
nt36532-y := nt36xxx.o nt36xxx_fw_update.o nt36xxx_ext_proc.o nt36xxx_mp_ctrlram.o
