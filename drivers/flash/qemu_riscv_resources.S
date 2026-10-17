/* Embeds system_resources.pbpack as binary data in the firmware */
.section .rodata.embedded_resources, "a"
.global _binary_system_resources_pbpack_start
.global _binary_system_resources_pbpack_end
.align 4
_binary_system_resources_pbpack_start:
.incbin "system_resources.pbpack"
_binary_system_resources_pbpack_end:
