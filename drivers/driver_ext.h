/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DRIVER_EXT_H
#define DRIVER_EXT_H
#include "laptop.h"
const void* driver_extension(uint32_t id,uint32_t version,uint32_t size);
void driver_power_merge(laptop_info_t*);
int driver_power_backlight(int percent);
/* a ring-3 module (drivers/drvhost.c) stopped: its devices and providers go */
void driver_ext_module_gone(int mod);

/* the extensions' calls for module mod (-1: a ring-0 module, 32-bit
 * kernel): what is registered is the module's, its callbacks run in its
 * host (64-bit). Structures and strings are the kernel's copies. */
#ifdef BANANA_DRIVER_EXT_H
bdrv_handle_t driver_net_add(int mod,const bdrv_net_device_t* d);
void driver_net_remove(int mod,bdrv_handle_t h);
int  driver_net_receive(int mod,bdrv_handle_t h,const void* f,uint32_t n);
bdrv_handle_t driver_wifi_add(int mod,const bdrv_wifi_radio_t* d);
void driver_wifi_remove(int mod,bdrv_handle_t h);
int  driver_wifi_receive(int mod,bdrv_handle_t h,const uint8_t* f,uint32_t n,int rssi);
int  driver_usb_add(int mod,const bdrv_usb_driver_t* d);
int  driver_usb_info(int mod,bdrv_handle_t h,bdrv_usb_info_t* out);
int  driver_usb_config(int mod,bdrv_handle_t h,unsigned cfg,void* out,unsigned capacity);
int  driver_usb_control(int mod,bdrv_handle_t h,uint8_t rt,uint8_t request,uint16_t value,uint16_t index,void* data,uint16_t n);
int  driver_usb_endpoint(int mod,bdrv_handle_t h,const bdrv_usb_endpoint_t* ep);
bdrv_handle_t driver_xfer_create(int mod,bdrv_handle_t dev,uint8_t ep,void* buf,uint32_t size);
int  driver_xfer_submit(int mod,bdrv_handle_t h);
int  driver_xfer_status(int mod,bdrv_handle_t h,uint32_t* actual);
int  driver_xfer_release(int mod,bdrv_handle_t h);
bdrv_handle_t driver_power_add(int mod,const bdrv_power_provider_t* d);
void driver_power_remove(int mod,bdrv_handle_t h);
int  driver_power_snapshot(bdrv_power_sample_t* out);
int  driver_usbc_status(unsigned port,bdrv_usbc_status_t* out);
int  driver_firmware_read(const char* path,uint32_t offset,void* out,uint32_t n);
#endif
#endif
