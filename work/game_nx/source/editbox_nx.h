/* editbox_nx.h -- Cocos2d-x Cocos2dxEditBoxHelper -> Nintendo Switch Swkbd bridge. */
#ifndef VK_EDITBOX_NX_H
#define VK_EDITBOX_NX_H

int  vk_editbox_create(int left, int top, int w, int h, float scale_x);
void vk_editbox_remove(int index);
void vk_editbox_set_text(int index, const char *text);
void vk_editbox_set_placeholder(int index, const char *text);
void vk_editbox_set_max_length(int index, int max_len);
void vk_editbox_set_input_mode(int index, int mode);
void vk_editbox_set_input_flag(int index, int flag);
void vk_editbox_set_return_type(int index, int rtype);
void vk_editbox_set_visible(int index, int visible);
void vk_editbox_open_keyboard(int index);
void vk_editbox_close_keyboard(int index);

/* Poll from main render loop right after eglSwapBuffers. Returns 1 if swkbd was shown. */
int  vk_editbox_poll(void);

#endif /* VK_EDITBOX_NX_H */
