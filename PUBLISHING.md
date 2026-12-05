# Đăng OniOnBSC lên GitHub

Giải nén gói **GitHub_Source**. Thư mục `OniOnBSC` bên trong là root của repo, có `README.md`, mã nguồn, giấy phép và script đóng gói. Dùng gói Windows x64 làm tệp đính kèm GitHub Release sau khi xác nhận quyền phân phối. Bản Windows dùng để cài và thử trong DAW.

## Tạo repository

Trên GitHub, tạo repo public tên `OniOnBSC`. Để repo trống vì gói source đã có README, LICENSE và .gitignore. Mở Git Bash trong thư mục đã giải nén rồi chạy, thay `TEN_GITHUB_CUA_BAN` bằng username của bạn.

```bash
git init -b main
git add .
git commit -m "Publish OniOnBSC 2.4.1"
git remote add origin https://github.com/TEN_GITHUB_CUA_BAN/OniOnBSC.git
git push -u origin main
```

Repo đã có sẵn thì đưa mã nguồn vào một branch của repo đó rồi mở pull request. Xem [hướng dẫn GitHub](https://docs.github.com/en/migrations/importing-source-code/using-the-command-line-to-import-source-code/adding-locally-hosted-code-to-github).

## Đăng release

1. Mở **Releases → Draft a new release**.
2. Tạo tag `v2.4.1` trên branch chứa bản đã build. Dùng `CHANGELOG.md` làm release notes.
3. Khi đủ thông tin phân phối, đính kèm ZIP Windows x64 vào Release. GitHub tự tạo link tải mã nguồn từ tag.

Bản Windows đầy đủ có Node.js, ONNX Runtime và Essentia.js. Giữ kèm các notice trong bundle và công bố mã nguồn tương ứng của Essentia cùng bản phát hành, theo thông tin tại `assets/essentia/SOURCE.txt`. Bản npm 0.1.3 xác định được tag Essentia.js, còn snapshot chính xác của backend Essentia C++ dùng để tạo WebAssembly chưa được xác minh riêng. Xác nhận phần này trước khi phát hành ZIP đầy đủ. Nếu bạn chưa xác nhận, có thể đăng repo mã nguồn và hướng dẫn người dùng tự lấy Essentia.js từ npm để build. Xác nhận quyền dùng lại artwork trong `Logo.hpp` và `GlassArtwork.hpp` trước khi mở repo public.

Tag, repo và Release do bạn tạo từ tài khoản GitHub của mình.
