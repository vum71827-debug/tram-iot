# Trạm nhiệt độ và đèn HW-479 qua Internet

Uno đo DHT11, cập nhật LCD và điều khiển D8. ESP nhận phản hồi bằng I²C, nối Wi-Fi 2,4 GHz rồi trao đổi với HiveMQ. Node.js lưu SQLite, gửi sự kiện Socket.IO và phục vụ API cho web. Đây là bản nâng cấp mạch Uno–ESP của bài WebServer.

## 1. Nạp thiết bị
1. Giữ mạch bài cũ. Uno D10 SDA → ESP IO4, D11 SCL → IO5, GND chung, mỗi dây tín hiệu kéo lên ESP 3V3 qua 1 kΩ. LCD dùng bus riêng Uno A4/A5. DHT11 DATA ở D2, đèn đỏ HW-479 ở D8 qua điện trở, nút nối IO6–GND.
2. Nếu Uno đã chạy sketch I²C JSON trước đó thì dùng tiếp. Khi cần nạp lại, mở firmware/Arduino_UNO_I2C/Arduino_UNO_I2C.ino, chọn Arduino Uno và cổng của Uno. Thư viện DHT sensor library, Adafruit Unified Sensor và hd44780.
3. Trong firmware/ESP32S3_MQTT, sao chép secrets.example.h thành secrets.h. Điền WIFI_SSID và WIFI_PASS, giữ đúng dấu ngoặc kép. MQTT_BASE trên ESP và backend phải giống hệt nhau. Có thể thay hậu tố bằng mã ngẫu nhiên riêng ở cả hai nơi.
4. Cài PubSubClient (Nick O’Leary) và gói bo esp32 by Espressif Systems. Mở ESP32S3_MQTT.ino, chọn ESP32S3 Dev Module và đúng cổng ESP, Upload. Serial Monitor 115200 hiển thị dữ liệu Uno. Cấp nguồn cả hai bo.

## 2. Chạy thử trên máy Windows
Cài Node.js 24 và Python 3. Trong PowerShell, mở thư mục dự án. Cửa sổ thứ nhất:
```powershell
cd backend
npm ci
$env:CONTROL_TOKEN="thay-bang-khoa-rieng-dai"
npm start
```
Cửa sổ thứ hai, tại thư mục dự án:
```powershell
cd frontend
py -m http.server 5173
```
Mở http://localhost:5173. Trong Setup nhập CONTROL_TOKEN rồi chọn Dashboard. Khóa nằm trong bộ nhớ trang, tải lại phải nhập lại. Nếu chỉ chạy web mà chưa cấp nguồn thiết bị, Dashboard báo offline. SQLite mặc định lưu backend/station.db. Dừng bằng Ctrl+C.

## 3. Topic và luồng xác nhận
Broker broker.hivemq.com, TCP 1883. Topic gốc mẫu huce/hung/tram-84d971cb68. Nối thêm hậu tố:
| Hậu tố | Bên gửi | Nội dung |
|---|---|---|
| /presence | ESP hoặc broker | online retained sau kết nối, offline retained bằng LWT khi mất kết nối |
| /telemetry | ESP mỗi 5 giây | JSON i2c, dht, temperature, humidity, led, pending. Số đo lỗi là null |
| /cmd | Backend | 1 bật hoặc 0 tắt, không retain |
| /led | ESP | Trạng thái chân đèn do Uno báo: 1, 0 hoặc null khi mất Uno |
Đèn hiển thị theo phản hồi Uno. Lịch sử ghi lần quan sát đầu và những lần đổi trạng thái. Không có cảm biến quang kiểm tra bóng có phát sáng. Bảng samples lưu các mẫu DHT hợp lệ theo thời gian backend nhận. Khi không có mẫu, thống kê để trống. LWT có độ trễ phát hiện mất mạng. Dashboard còn kiểm tra độ mới của bản tin trong 16 giây.

## 4. GitHub → Render → Vercel
1. Tạo repository GitHub trống trong tài khoản của bạn. Mở terminal tại thư mục có .gitignore và render.yaml, dùng các lệnh sau (thay URL):
```sh
git init -b main
git add .
git status
git commit -m "Tram IoT Uno ESP32 MQTT"
git remote add origin https://github.com/TAI_KHOAN/TEN_REPO.git
git push -u origin main
```
2. Render → New → Blueprint → kết nối repo. render.yaml đặt root backend, build npm ci, start npm start, Node 24, DB_PATH=/var/data/station.db và disk 1 GB. Blueprint chọn Starter có phí để giữ SQLite qua deploy. Chỉ xác nhận tạo dịch vụ nếu đồng ý chi phí. Chạy thử trên máy dùng cùng mã và không cần disk Render.
3. Đặt CORS_ORIGIN bằng URL production Vercel dự kiến, ví dụ https://ten-du-an.vercel.app, không có dấu / cuối. MQTT_BASE trùng ESP. CONTROL_TOKEN được Render tạo, lấy trong Environment cho người có quyền điều khiển. Khi Render Live, mở https://TEN-BACKEND.onrender.com/api/state để kiểm tra.
4. Vercel → Add New Project → Import repo, Root Directory = frontend, Framework = Other. Trong Environment Variables đặt API_URL bằng URL HTTPS Render thực tế. File vercel.json chạy node build.cjs và xuất dist. Deploy. Sao chép URL production thực tế về CORS_ORIGIN trên Render, lưu và khởi động lại. Nếu thay API_URL trên Vercel, redeploy frontend.
5. Mở URL Vercel bằng 4G. Kiểm tra số đo, đổi đèn bằng nút vật lý và bằng web, sau đó rút ESP để kiểm tra offline. Khi điện thoại chỉ mất kết nối với backend, trang báo riêng lỗi đó.

## 5. Kiểm thử và thuyết trình
- Dashboard: tắt Auto, nhập khóa ở Setup, bấm Bật/Tắt. Kiểm tra HW-479, LCD và lịch sử. Lệnh chờ quá 8 giây sẽ hết hạn phía giao diện.
- Setup: mặc định tắt Auto. Bật Auto và lưu. Nhiệt độ ≥ ngưỡng cao (mặc định 30 °C) thì bật đèn cảnh báo; ≤ ngưỡng thấp (26 °C) thì tắt. Giữa hai ngưỡng giữ trạng thái. Thử bằng cách thay ngưỡng quanh số đo hiện tại. Nút vật lý vẫn hoạt động. Trong Auto, lần đánh giá tiếp theo sẽ áp dụng ngưỡng.
- Analytics: chọn 1/6/24 giờ, xem đồ thị nhiệt độ, min/max/trung bình/số mẫu và nhật ký đèn. Dữ liệu hiển thị theo múi giờ của trình duyệt.
- API đọc: GET /api/state, GET /api/history?hours=6. API ghi dùng Authorization: Bearer <CONTROL_TOKEN>. POST /api/led nhận {"led":1}; POST /api/config nhận {"auto":1,"low":26,"high":30}. Socket.IO gửi sự kiện state.
- Broker HiveMQ public phục vụ thực hành. Người biết topic có thể đọc hoặc publish trực tiếp, kể cả lệnh. CONTROL_TOKEN chỉ bảo vệ API web. Không đưa mật khẩu, token, dữ liệu riêng tư vào topic hoặc payload.

Tài liệu: https://render.com/docs/disks · https://vercel.com/docs/deployments · https://www.hivemq.com/mqtt/public-mqtt-broker/
