#!/bin/bash
# Usage: ./size.sh app.elf

if [[ "${GCC_PATH}" != "" ]]; then
	DEFAULT_OBJDUMP=${GCC_PATH}/arm-none-eabi-objdump
else
	DEFAULT_OBJDUMP=arm-none-eabi-objdump
fi

OBJDUMP=${OBJDUMP:-$DEFAULT_OBJDUMP}

elf_file=$1

function get_symbol {
	name=$1
	objdump_cmd="$OBJDUMP -t $elf_file"
	size=$($objdump_cmd | grep " ${name}$" | head -n 1 | cut -d " " -f1 | tr 'a-f' 'A-F')
	if [[ -z "$size" ]]; then
		echo 0
	else
		printf "$((16#${size}))\n"
	fi
}

function get_section_length {
	name=$1
	start=$(get_symbol "__${name}_start__")
	end=$(get_symbol "__${name}_end__")
	echo $(( $end - $start ))
}

function print_usage {
	symbol=$1
	length_symbol=$2
	usage=$(get_section_length $symbol)
	length=$(get_symbol $length_symbol)
	free=$(( $length - $usage ))
	freehr=$(printf "%.3f" "$(( ($free * 1000000) / 1024 / 1024 ))e-6")
	echo -e "$symbol\t$usage / $length\t($free bytes free ($freehr MB))"
}

print_usage itcram   __ITCMRAM_LENGTH__
cps1_itcm_sz=$(get_symbol _OVERLAY_CPS1_ITCM_SIZE)
nes_itcm_sz=$(get_symbol _OVERLAY_NES_FCEU_ITCM_SIZE)
mvs_itcm_sz=$(get_symbol _OVERLAY_MVS_ITCM_SIZE)
snes_itcm_sz=$(get_symbol _OVERLAY_SNES_ITCM_SIZE)
gen_itcm_sz=$(get_symbol _OVERLAY_GEN_ITCM_SIZE)
itcm_core=$(get_section_length itcram)
itcm_len=$(get_symbol __ITCMRAM_LENGTH__)
echo -e "itcm_cps1\t$((itcm_core + cps1_itcm_sz)) / $itcm_len\t($((itcm_len - itcm_core - cps1_itcm_sz)) bytes free; overlay=$cps1_itcm_sz B)"
echo -e "itcm_nes\t$((itcm_core + nes_itcm_sz)) / $itcm_len\t($((itcm_len - itcm_core - nes_itcm_sz)) bytes free; overlay=$nes_itcm_sz B)"
echo -e "itcm_mvs\t$((itcm_core + mvs_itcm_sz)) / $itcm_len\t($((itcm_len - itcm_core - mvs_itcm_sz)) bytes free; overlay=$mvs_itcm_sz B)"
echo -e "itcm_snes\t$((itcm_core + snes_itcm_sz)) / $itcm_len\t($((itcm_len - itcm_core - snes_itcm_sz)) bytes free; overlay=$snes_itcm_sz B)"
echo -e "itcm_gen\t$((itcm_core + gen_itcm_sz)) / $itcm_len\t($((itcm_len - itcm_core - gen_itcm_sz)) bytes free; overlay=$gen_itcm_sz B)"

# DTCRAM is a special case
dtc_size=$(get_symbol __DTCMRAM_LENGTH__)
dtc_free=$(get_section_length dtc_padding)
dtc_usage=$(( dtc_size - dtc_free ))
echo -e "dtcram\t$dtc_usage / $dtc_size ($dtc_free bytes free)"
dtcm_emu_len=$(get_section_length dtcm_emu)
dtcm_gen_use=$(get_section_length dtcm_emu_gen)
echo -e "dtcm_gen\t$dtcm_gen_use / $dtcm_emu_len ($((dtcm_emu_len - dtcm_gen_use)) bytes free)"

print_usage ram_uc           __RAM_UC_LENGTH__
print_usage ram_emu_nes_fceu __RAM_EMU_LENGTH__
print_usage ram_emu_cps1     __RAM_EMU_LENGTH__
print_usage ram_emu_mvs      __RAM_EMU_LENGTH__
print_usage ram_emu_snes     __RAM_EMU_LENGTH__
print_usage ram_emu_gen      __RAM_EMU_LENGTH__
print_usage ahbram           __AHBRAM_LENGTH__
print_usage sram4            __SRAM4_LENGTH__
print_usage flash            __FLASH_LENGTH__
print_usage extflash         __EXTFLASH_LENGTH__
print_usage offsaveflash     __OFFSAVEFLASH_LENGTH__
print_usage saveflash        __SAVEFLASH_LENGTH__
print_usage fbflash          __FBFLASH_LENGTH__
