cmake_minimum_required(VERSION 3.10)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(application)

# Build the sample documents in data/ into an image for the "locfd" FAT
# partition, which the app mounts at /int. Enabled with -DFAT=1 (the
# Makefile's FAT=1), matching the wear-levelled mount in main.c.
if(FAT)
    fatfs_create_spiflash_image(locfd data FLASH_IN_PROJECT)
endif()
