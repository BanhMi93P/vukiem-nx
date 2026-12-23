# Kế hoạch Port Vũ Kiếm Offline (v1.32) → Nintendo Switch

## Mục tiêu & Kiến trúc đã chốt
1. **Triển khai Loose Files 100% (không cần `.apk` trên thẻ nhớ Switch)**:
   - Toàn bộ `assets/` (`1,032` file), `libMyGame.so` (`15.0 MB`), `libfmodM.so` (`4.1 MB`), `server_data/pak/*`, và bộ data mới nhất từ R2 (`51` file, `3,155.99 MB`, `version=1811`) đều được giải nén và đặt sẵn trong `output/vukiem_nx/`.
   - Khi test trên Switch, chỉ cần chép thư mục `output/vukiem_nx/` vào `sdmc:/switch/vukiem_nx/` một lần duy nhất; các vòng sửa lỗi sau chỉ cần chép đè `vukiem_nx.nro` và gửi lại `logs/latest.log`.
2. **Engine & Đồ họa**: Cocos2d-x 3.x C++ + OpenGL ES 2.0 qua `switch-mesa` (`-lEGL -lGLESv2 -lglapi -ldrm_nouveau`), âm thanh OpenSL ES → SDL2 (`opensles.c`).
3. **Offline 100% & Giữ nguyên NPC Người Chơi AI**:
   - Server cục bộ JX1 + Bot/AI (`libfmodM.so`, `FMOD_System_Create`) chạy ngay trong cùng tiến trình `.nro` qua `nx_loopback.c` (`127.0.0.1`, hoạt động cả ở Airplane Mode).
   - Toàn bộ save (`offline_save.db`, `settings.db`, `jx50ai/`) chuyển hướng về `sdmc:/switch/vukiem_nx/saves/`.

## Lộ trình 6 Giai đoạn
- **Giai đoạn 0 (Hoàn tất)**: Audit APK (`temp/symbol_matrix.md`, `temp/jni_audit.txt`), reverse link tải R2 (`pub-a2d04292a3664c9bb9b448c9540d7614.r2.dev`), tải đủ `51/51` file data mới nhất (`3,155.99 MB`) + giải nén loose assets vào `output/vukiem_nx/`.
- **Giai đoạn 1 (Hoàn tất build PC — Chờ test Switch thật)**: Xây dựng `work/game_nx/vukiem_nx.nro` (`424/424` symbol phủ hết `libMyGame.so` + `libfmodM.so`, `dlopen/dlsym`, `nx_loopback`, loose `AAssetManager`, `opensles`, `crash_handler`, `debug_log`, Milestone 1 self-test).
- **Giai đoạn 2**: Bring-up Cocos2d-x GLES2 + `Cocos2dxBitmap` (font tiếng Việt) + `Cocos2dxDataManager` / `Cocos2dxDownloader` JNI trên Switch thật.
- **Giai đoạn 3**: Kích hoạt server `libfmodM.so` qua `127.0.0.1`, kiểm chứng save `offline_save.db` + NPC Người Chơi AI + kiểm chứng thực tế cơ chế đọc loose `.ini` & mã hóa `offline_save.db`.
- **Giai đoạn 4**: Cảm ứng đa điểm, bàn phím `swkbd`, điều khiển Joy-Con (`controls.ini`), tối ưu đọc `.pak` & Docked/Handheld.
- **Giai đoạn 5**: App Homebrew Companion (`vukiem_tool.nro`) quản lý/backup save & chỉnh sửa cấu hình/tỉ lệ trong phạm vi kỹ thuật hợp lệ.
- **Giai đoạn 6**: Đóng gói hoàn chỉnh & kiểm thử dài hơi ở Airplane Mode.
