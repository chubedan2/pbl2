// Chống #include lặp lại nhiều lần trong cùng một đơn vị biên dịch
#pragma once

// Tái sử dụng mảng động tự cài đặt để lưu trữ dữ liệu trên RAM
#include "../Structure/DynamicArray.h"

// ===== THƯ VIỆN CHUẨN BÊN NGOÀI & LÝ DO DÙNG =====
#include <filesystem>  // Thao tác đường dẫn/thư mục/file: exists, create_directories, rename, remove
#include <fstream>     // Đọc/ghi file văn bản: std::ifstream, std::ofstream
#include <functional>  // Cung cấp std::function để LƯU các hàm callback (đọc ID, đọc/ghi dòng text)
#include <stdexcept>   // Ngoại lệ chuẩn: std::invalid_argument, std::runtime_error
#include <string>      // Kiểu chuỗi cho đường dẫn và ID
#include <utility>     // std::move để chuyển quyền sở hữu biến thay vì copy

namespace restaurant {

// Lớp khung (template) dùng chung cho cả 6 Repository (Table, MenuItem, DiningSession,
// Order, Bill, Payment) -> khỏi viết lặp lại logic đọc/ghi/lưu nguyên tử 6 lần.
template <typename T>
class FileRepository {
public:
    // Khai báo 3 kiểu hàm callback (giống "cắm plug-in" cho từng Model):
    // - IdReader: lấy ra chuỗi ID của đối tượng T (vì FileRepository không biết tên getter của T)
    // - Writer: chuyển 1 đối tượng T thành text ghi ra luồng output
    // - Reader: đọc text từ luồng input và dựng ngược thành 1 đối tượng T
    //
    // Dùng std::function (thay vì template như DynamicArray::findIndex) vì 3 hàm này
    // phải được LƯU LẠI thành biến thành viên để dùng suốt vòng đời của Repository.
    typedef std::function<std::string(const T&)> IdReader;
    typedef std::function<void(std::ostream&, const T&)> Writer;
    typedef std::function<T(std::istream&)> Reader;

    // Constructor: nhận đường dẫn file + 3 callback, kiểm tra cấu hình rồi nạp dữ liệu ngay (load)
    FileRepository(const std::string& path,
                   IdReader idReader,
                   Writer writer,
                   Reader reader)
        : path_(path),
          idReader_(std::move(idReader)),  // move để đỡ copy đối tượng std::function
          writer_(std::move(writer)),
          reader_(std::move(reader)),
          items_() {
        // Kiểm tra fail-fast: thiếu đường dẫn hoặc bất kỳ callback nào rỗng (!idReader_...) -> chặn ngay
        if (path_.empty() || !idReader_ || !writer_ || !reader_) {
            throw std::invalid_argument("File repository configuration is invalid");
        }
        // Đồng bộ dữ liệu từ file .txt lên RAM ngay khi khởi tạo Repository
        load();
    }

    // Trả về tham chiếu chỉ-đọc (const) tới toàn bộ mảng -> không copy tốn RAM,
    // và không cho bên ngoài tự pushBack/removeAt trực tiếp làm lệch với file .txt trên đĩa.
    const DynamicArray<T>& getAll() const noexcept {
        return items_;
    }

    // Tìm theo ID (bản chỉ-đọc): không thấy trả nullptr, thấy trả con trỏ tới phần tử trong items_
    const T* findById(const std::string& id) const {
        const std::size_t index = findIndex(id);
        return index == DynamicArray<T>::npos ? nullptr : &items_[index];
    }

    // Overload bản cho phép sửa (dùng khi tầng nội bộ cần lấy con trỏ không phải const)
    T* findById(const std::string& id) {
        const std::size_t index = findIndex(id);
        return index == DynamicArray<T>::npos ? nullptr : &items_[index];
    }

    // ===== 3 HÀM GHI DỮ LIỆU (add / update / erase) =====
    // Cả 3 đều theo đúng mẫu "COPY -> SỬA BẢN TẠM -> GHI FILE -> SWAP" (Strong Exception Safety):
    // nếu ghi đĩa bị lỗi (đầy ổ, mất quyền...) thì mảng items_ trên RAM vẫn nguyên vẹn 100%,
    // không bao giờ xảy ra cảnh RAM đã thêm/xóa nhưng file .txt chưa cập nhật.

    bool add(const T& item) {
        const std::string id = idReader_(item);
        // Chặn trùng ID trước khi tốn công copy mảng hay ghi file
        if (findIndex(id) != DynamicArray<T>::npos) {
            return false;
        }

        DynamicArray<T> next(items_);  // 1. Copy sang bản tạm
        next.pushBack(item);           // 2. Thêm trên bản tạm
        persist(next);                 // 3. Ghi bản tạm xuống đĩa (lỗi ở đây sẽ ném exception & thoát)
        items_.swap(next);             // 4. Ghi đĩa thành công mới tráo con trỏ O(1), noexcept!
        return true;                   // Ra khỏi hàm, `next` (đang giữ mảng cũ) tự hủy sạch RAM
    }

    bool update(const T& item) {
        const std::size_t index = findIndex(idReader_(item));
        // Không tồn tại ID cần cập nhật -> trả false luôn
        if (index == DynamicArray<T>::npos) {
            return false;
        }

        DynamicArray<T> next(items_);
        next[index] = item;
        persist(next);
        items_.swap(next);
        return true;
    }

    bool erase(const std::string& id) {
        const std::size_t index = findIndex(id);
        if (index == DynamicArray<T>::npos) {
            return false;
        }

        DynamicArray<T> next(items_);
        next.removeAt(index);
        persist(next);
        items_.swap(next);
        return true;
    }

private:
    // Tìm tuyến tính O(n) theo ID trên mảng items_ hiện tại
    std::size_t findIndex(const std::string& id) const {
        for (std::size_t i = 0; i < items_.size(); ++i) {
            if (idReader_(items_[i]) == id) {
                return i;
            }
        }
        return DynamicArray<T>::npos;
    }

    // Đọc toàn bộ file .txt lên RAM (kiểm tra chặt mọi lỗi định dạng — nguyên tắc fail-fast)
    void load() {
        std::ifstream input(path_.c_str());
        if (!input.is_open()) {
            // Phân biệt 2 tình huống:
            // - Chưa tồn tại file (lần đầu mở app) -> hợp lệ, để items_ rỗng rồi thoát.
            // - File CÓ tồn tại nhưng không mở được (lỗi quyền đọc, là thư mục...) -> NÉM LỖI NGAY,
            //   tránh im lặng coi như rỗng rồi lần save sau ghi đè mất sạch dữ liệu thật!
            if (!std::filesystem::exists(path_)) {
                return;
            }
            throw std::runtime_error("Could not open repository file: " + path_);
        }

        // Dòng đầu tiên (header) bắt buộc phải là số lượng bản ghi.
        // Chính dòng này bắt lỗi "not-a-record-count" trong testRepositoryRejectsMalformedData!
        std::size_t count = 0;
        if (!(input >> count)) {
            throw std::runtime_error("Invalid repository file header: " + path_);
        }

        // Đọc vào mảng tạm `loaded` (chỉ tráo vào items_ khi đọc trọn vẹn không lỗi)
        DynamicArray<T> loaded;
        for (std::size_t i = 0; i < count; ++i) {
            T item = reader_(input);
            // Chặn file bị sửa tay dẫn tới trùng ID giữa 2 bản ghi
            if (findIndexIn(loaded, idReader_(item)) != DynamicArray<T>::npos) {
                throw std::runtime_error("Duplicate ID in repository file: " + path_);
            }
            loaded.pushBack(std::move(item));  // move vào loaded để tránh copy thừa
        }

        // Bỏ qua toàn bộ khoảng trắng/xuống dòng còn sót lại ở cuối file (std::ws)
        input >> std::ws;
        // Nếu vẫn CHƯA chạm cuối file (eof) -> file có dữ liệu rác thừa phía sau -> báo lỗi ngay
        if (!input.eof()) {
            throw std::runtime_error("Unexpected trailing data in repository file: " + path_);
        }
        items_.swap(loaded);
    }

    // Ghi dữ liệu ra đĩa an toàn bằng cơ chế: TẠO FILE .tmp -> GHI & FLUSH -> ĐÓNG -> RENAME
    void persist(const DynamicArray<T>& items) const {
        // Tự tạo thư mục cha (vd: "data/") nếu chưa có để lệnh mở file không bị lỗi
        const std::filesystem::path target(path_);
        const std::filesystem::path parent = target.parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent);
        }

        const std::string temporaryPath = path_ + ".tmp";
        // Khối { ... } này CỐ TÌNH đặt riêng để ép `output` tự đóng file (nhờ destructor RAII)
        // TRƯỚC khi gọi lệnh rename bên dưới (tránh đổi tên khi file vẫn đang mở / chưa đóng).
        {
            // std::ios::trunc: nếu còn sót file .tmp cũ từ lần lỗi trước thì xóa sạch nội dung cũ
            std::ofstream output(temporaryPath.c_str(), std::ios::trunc);
            if (!output.is_open()) {
                throw std::runtime_error("Could not write repository file: " + temporaryPath);
            }

            // Ghi số lượng bản ghi ở dòng đầu (khớp với `input >> count` bên hàm load)
            output << items.size() << '\n';
            for (std::size_t i = 0; i < items.size(); ++i) {
                writer_(output, items[i]);
                output << '\n';
                // Kiểm tra lỗi ghi ngay trong vòng lặp (vd: hết dung lượng ổ đĩa)
                if (!output) {
                    throw std::runtime_error("Failed while writing repository file: " + temporaryPath);
                }
            }
            // Ép đẩy toàn bộ dữ liệu từ bộ đệm (buffer) xuống file trước khi đóng
            output.flush();
            if (!output) {
                throw std::runtime_error("Failed to flush repository file: " + temporaryPath);
            }
        }  // Tới đây `output` tự động close() xong

        // Đổi tên file .tmp đè lên file thật (ghi nguyên tử / atomic replace trên POSIX):
        // nếu đang ghi file .tmp mà mất điện thì file .txt gốc vẫn nguyên vẹn.
        std::error_code error;
        std::filesystem::rename(temporaryPath, target, error);
        if (error) {
            // Đổi tên thất bại -> dọn file .tmp thừa rồi báo lỗi rõ nguyên nhân
            std::filesystem::remove(temporaryPath);
            throw std::runtime_error("Could not replace repository file: " + path_ +
                                     " (" + error.message() + ")");
        }
    }

    // Hàm static tìm ID trên MỘT mảng bất kỳ (dùng lại được cho biến tạm `loaded` trong load())
    static std::size_t findIndexIn(const DynamicArray<T>& items,
                                   const std::string& id,
                                   const IdReader& idReader) {
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (idReader(items[i]) == id) {
                return i;
            }
        }
        return DynamicArray<T>::npos;
    }

    // Bản tiện lợi không static: tự truyền sẵn biến thành viên idReader_
    std::size_t findIndexIn(const DynamicArray<T>& items,
                            const std::string& id) const {
        return findIndexIn(items, id, idReader_);
    }

    std::string path_;       // Đường dẫn tới file .txt (vd: "data/tables.txt")
    IdReader idReader_;      // Hàm lấy ID từ 1 đối tượng T
    Writer writer_;          // Hàm ghi 1 đối tượng T thành text
    Reader reader_;          // Hàm đọc text thành 1 đối tượng T
    DynamicArray<T> items_;  // Toàn bộ dữ liệu hiện hành trên RAM
};

}  // namespace restaurant
