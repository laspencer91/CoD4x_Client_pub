SECTION .rdata align=16
global smoke_noise, smoke_noise_end, smoke_shaders, smoke_shaders_end
smoke_noise: incbin "noise128.rgba"
smoke_noise_end:
smoke_shaders: incbin "smoke.shaders"
smoke_shaders_end:
