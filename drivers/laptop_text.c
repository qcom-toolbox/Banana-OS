/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The laptop's battery, lid and panel, and its USB-C ports, as text:
 * /proc/hw/laptop and usbc; the 32-bit shell's laptop and usbc */
#include "laptop.h"
#include "kstring.h"
#include "timer.h"
static void put(textbuf_t* tb,const char* fmt,...) __attribute__((format(printf, 2, 3)));
static void put(textbuf_t* tb,const char* fmt,...) {
    char b[256];__builtin_va_list ap;__builtin_va_start(ap,fmt);
    kvsnprintf(b,sizeof(b),fmt,ap);__builtin_va_end(ap);tb_put(tb,b);
}
void laptop_print(textbuf_t* tb) {
    laptop_info_t p;laptop_get_info(&p);
    put(tb,"ACPI AML: %s (%s), EC: %s\n",p.runtime?"ready":"unavailable",p.status,p.ec?"present":"none");
    put(tb,"AC adapter: %s, lid: %s\n",!p.ac_present?"not reported":p.ac_online?"online":"offline",p.lid<0?"not reported":p.lid?"open":"closed");
    if(!p.battery_count) tb_line(tb,"Battery: no ACPI battery reported");
    for(int i=0;i<p.battery_count;i++) {
        laptop_battery_t* b=&p.batteries[i];
        if(!b->present) { put(tb,"BAT%d: absent\n",i);continue; }
        put(tb,"BAT%d: %s %s\n",i,b->model,b->chemistry);
        if(!b->valid) { tb_line(tb,"  telemetry unavailable");continue; }
        put(tb,"  %d%%, %s%s, %u mV\n",b->percent,b->state&2?"charging":b->state&1?"discharging":"idle",b->state&4?" (critical)":"",b->millivolts);
        put(tb,"  remaining/full/design: %u/%u/%u %s, rate %u %s\n",
             b->remaining,b->full,b->design,b->unit?"mAh":"mWh",b->rate,b->unit?"mA":"mW");
        if(b->minutes>=0) put(tb,"  estimated remaining: %d minutes\n",b->minutes);
    }
    if(p.brightness>=0) put(tb,"Panel backlight: %d%%%s\n",p.brightness,p.brightness_pending?" (change queued)":"");
    put(tb,"AML allocations: %u KiB; sample age: %u ms\n",p.aml_bytes/1024,(uint32_t)(timer_ms()-p.updated_ms));
}
void usbc_print(textbuf_t* tb) {
    laptop_info_t p;laptop_get_info(&p);ucsi_t* u=&p.usbc;
    if(!u->ready) {
        if(u->version) put(tb,"USB-C: UCSI version %x is unsupported or failed to initialize\n",u->version);
        else tb_line(tb,"USB-C: no ready ACPI UCSI interface");
        return;
    }
    put(tb,"UCSI %x, USB PD %x, Type-C %x, %u connector(s)%s\n",u->version,u->pd_version,u->typec_version,u->num_ports,u->failed?" (transport failed)":"");
    if(u->role_result) put(tb,"Last role request: port %u %s, %s\n",u->role_port,
        u->role_source?"source":"sink",u->role_result>0?"command accepted (check actual role below)":"failed");
    if(u->last_error) {
        put(tb,"Last command failure: 0x%x, %s\n",u->error_command,ucsi_error_text(u->last_error));
        if(u->last_error==UCSI_ERROR_FIRMWARE) put(tb,"  PPM 0x%x: %s\n",u->ppm_error,ucsi_ppm_error_text(u->ppm_error));
    }
    for(unsigned i=0;i<u->num_ports;i++) {
        ucsi_port_t* c=&u->ports[i];
        if(!c->valid) { put(tb,"USB-C %u: status unavailable\n",i+1);continue; }
        if(!c->connected) { put(tb,"USB-C %u: disconnected\n",i+1);continue; }
        const char* mode=c->mode==3?"USB Power Delivery":c->mode==4?"Type-C 1.5 A":c->mode==5?"Type-C 3 A":c->mode==2?"Battery Charging":"USB default";
        put(tb,"USB-C %u: connected, %s, %s\n",i+1,c->source?"source (supplying power)":"sink (receiving power)",mode);
        if(c->mode==3) {
            if(c->contract_valid) {
                if(c->millivolts) put(tb,"  contract: %u mV, %u mA, %u mW\n",c->millivolts,c->milliamps,c->milliwatts);
                else put(tb,"  contract: %u mW (voltage not reported)\n",c->milliwatts);
            } else put(tb,"  contract details unavailable; RDO 0x%x\n",c->rdo);
        }
        put(tb,"  battery charging: %s\n",c->charging==1?"nominal":c->charging==2?"slow":c->charging==3?"trickle":"not charging");
    }
    put(tb,"Last snapshot: %u ms ago; command errors: %u\n",(uint32_t)(timer_ms()-u->last_ms),u->errors);
    tb_line(tb,"PD policy is managed by firmware. USB4/Thunderbolt and display Alt Modes require separate drivers.");
}
