# Vu Kiem Offline NX (`vukiem-nx`)

Offline Nintendo Switch homebrew port of **Vũ Kiếm Offline** (`com.dbgame.vukiemoff`, Android `arm64-v8a` **v1.36** + R2 `s6` data `version=6004`).

## Tính năng chính
- Chạy **offline 100%** (tích hợp cả client `libMyGame.so` và server cục bộ `libfmodM.so` qua loopback `127.0.0.1`).
- Âm thanh nhạc nền & hiệu ứng (SDL2 + soft-pause chống tắt nhạc thành thị khi bấm `A`).
- Font tiếng Việt đầy đủ (giải quyết thiếu ký tự tooltip).
- Hỗ trợ bàn phím ảo Switch (`swkbd`) khi đăng nhập / tạo nhân vật / nhập văn bản.
- Điều khiển tối ưu cho Nintendo Switch:
  - **Cần trái (Left Joy-Con)**: di chuyển (đã ẩn nút joystick ảo & icon Zalo/FB).
  - **Nút `A`**: tự động trò chuyện với NPC thoại gần nhất (`<= 220 MPS`); nếu không có NPC gần sẽ đánh thường.
  - **Tổ hợp `L + R + B`**: gỡ kẹt nhân vật (lần 1 đưa về đường chính an toàn của map hiện tại theo `City*.map`; nếu đã ở gần điểm an toàn, lần 2 `ChangeWorld` sang quảng trường `Ba Lăng Huyện` / `Giang Tân Thôn`).
  - **Nút `+`**: thoát về Homebrew Menu.
- NPC **`Cẩm Nang`** / **`Hỗ Trợ Tân Thủ`** (tự spawn tại các thôn/thành): Gợi ý nhiệm vụ theo cấp, Hồi phục miễn phí, Mua Thần Hành Phù, Đồng Hành / Bot (`800 Xu`), Gỡ kẹt.
- Đã chặn khung trống `KuiTalkDialog1` (`msg=''`, `kind=1`) xuất hiện khi mở bản đồ.
- Lưu trữ save tại `sdmc:/switch/vukiem_nx/saves/`.

## Cài đặt trên Nintendo Switch (từ Release `v1.36`)
1. Tải cả 3 file nén từ mục **Releases**:
   - `vukiem_nx_v1.36_base.zip` (`vukiem_nx.nro`, `base.apk`, `libMyGame.so`, `libfmodM.so`, `assets/`, `server_data/`, `debug.cfg`)
   - `vukiem_nx_v1.36_data_part1.zip` (dữ liệu `data/` phần 1)
   - `vukiem_nx_v1.36_data_part2.zip` (dữ liệu `data/` phần 2)
2. Giải nén **cả 3 file** vào `sdmc:/switch/` (gộp chung vào một thư mục `sdmc:/switch/vukiem_nx/`).
3. Chạy **Vu Kiem Offline NX** qua **Title Override** (giữ `R` khi mở 1 game bất kỳ — không chạy qua Album/Applet Mode vì thiếu RAM).
4. **Hướng dẫn đăng nhập**: Khi vào màn hình đăng nhập trong game, nhấn **Chơi ngay** để vào thẳng game (**KHÔNG** nhấn **Tạo tài khoản**).
5. Các bản cập nhật sau chỉ cần ghi đè file `vukiem_nx.nro` đơn lẻ vào `sdmc:/switch/vukiem_nx/`.

## Cấu trúc mã nguồn
- `work/game_nx/` — Homebrew loader & runtime shim (`so_util.c`, `main.c`, `imports.c`, `audio_jni.c`, `jni_fake.c`, `libc_shim.c`, `nx_loopback.c`, `editbox_nx.c`, `android_fs.c`, `opensles.c`, `text_bitmap.c`, `crash_handler.c`, `debug_log.c`).
- `tools/` — Script kiểm tra APK, giải mã crash log, tải & stage dữ liệu.
- `technical.md` — Nhật ký kỹ thuật và kết quả kiểm thử từng vòng (Test #1 → Test #42).
- `PLAN.md` — Kế hoạch port ban đầu.

## Build từ mã nguồn
Cần **devkitPro** (`devkitA64`, `libnx`, `switch-mesa`, `switch-sdl2`, ...):
```bash
cd work/game_nx
make -j4
```
