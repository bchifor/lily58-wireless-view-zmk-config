// Host program: draws one screen state with the real LVGL library and prints it as 0/1 text.
// args: left% minutes-on-usb(-1=on battery) right% usb profile connected layer
#include <stdlib.h>
static lv_color_t c1[68*68],c2[68*68],c3[68*68],fb[160*68];
static void fl(lv_disp_drv_t*d,const lv_area_t*a,lv_color_t*p){(void)a;(void)p;lv_disp_flush_ready(d);}
int main(int n,char**v){(void)n;lv_init();static lv_disp_draw_buf_t b;static lv_disp_drv_t dr;lv_disp_draw_buf_init(&b,fb,0,160*68);lv_disp_drv_init(&dr);dr.hor_res=160;dr.ver_res=68;dr.draw_buf=&b;dr.flush_cb=fl;dr.full_refresh=1;lv_disp_drv_register(&dr);
 lv_obj_t*s=lv_scr_act(),*o=lv_obj_create(s);lv_obj_remove_style_all(o);lv_obj_set_size(o,160,68);
 lv_obj_t*t=lv_canvas_create(o);lv_obj_align(t,LV_ALIGN_TOP_RIGHT,0,0);lv_canvas_set_buffer(t,c1,68,68,LV_IMG_CF_TRUE_COLOR);
 t=lv_canvas_create(o);lv_obj_align(t,LV_ALIGN_TOP_LEFT,24,0);lv_canvas_set_buffer(t,c2,68,68,LV_IMG_CF_TRUE_COLOR);
 t=lv_canvas_create(o);lv_obj_align(t,LV_ALIGN_TOP_LEFT,-44,0);lv_canvas_set_buffer(t,c3,68,68,LV_IMG_CF_TRUE_COLOR);
 struct status_state st={0};st.battery=atoi(v[1]);st.charging=atoi(v[2])>=0;st.charging_minutes=st.charging?atoi(v[2]):0;st.peripheral_battery=atoi(v[3]);st.selected_endpoint.transport=atoi(v[4])?0:1;st.active_profile_index=atoi(v[5]);st.active_profile_connected=atoi(v[6]);st.active_profile_bonded=st.active_profile_index<2;st.profiles_bonded[0]=st.profiles_bonded[1]=true;st.layer_label=v[7];
 draw_top(o,c1,&st);draw_middle(o,c2,&st);draw_bottom(o,c3,&st);lv_refr_now(NULL);
 for(int y=0;y<160;y++){for(int x=0;x<68;x++)putchar(48+!fb[x*160+159-y].full);putchar(10);}return 0;}
