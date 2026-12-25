#pragma once
// Test model definitions for storm-schema — mirrors shared/models/
// but without gtest dependency (avoids C++26 module conflicts).
// Models are in namespace `schema` for auto-discovery via reflection.
// import std; migration (issue #326): no std #includes here — std types come
// from the importing TU's `import storm; import std;`. A textual std #include in
// this header would clash with the std module already active in the consuming TU.

namespace schema {

// Declared before the models their foreign keys point at, defined at the end (#1072): reflection
// lists a model where it is first declared.
struct Shipment;
struct Depot;
struct Parcel;
struct Receipt;

struct Person {
    [[= storm::primary]] int id{};
    [[= storm::unique]] std::string name;
    int age{};
    double salary{};
    bool is_active{};
    int years_experience{};
    [[= storm::indexed]] std::string department;
    std::optional<int> score;
    std::optional<std::string> nickname;
    std::vector<std::uint8_t> avatar;
};

struct SimpleRecord {
    [[= storm::primary]] int id{};
    std::string name;
    int value{};
};

struct Message {
    [[= storm::primary]] int id{};
    std::string content;
    int value{};
    [[= storm::fk<>]] Person sender;
};

enum class Color : int { Red = 0, Green = 1, Blue = 2 };

struct ExtendedTypes {
    [[= storm::primary]] int id{};
    std::int64_t big_num{};
    double precise{};
    float approx{};
    unsigned int u_int{};
    long long ll_signed{};
    std::optional<double> opt_double;
    std::optional<std::int64_t> opt_int64;
    std::string label;
    signed char tiny_signed{};
    unsigned char tiny_unsigned{};
    char single_char{};
    Color color{Color::Red};
    std::chrono::year_month_day date_field{std::chrono::year{2000} / std::chrono::January / std::chrono::day{1}};
    std::chrono::system_clock::time_point datetime_field{};
    std::chrono::seconds duration_field{};
    std::filesystem::path file_path;
    std::vector<std::byte> raw_data;
    storm::UUID uuid_field;
    std::optional<Color> opt_color;
    std::optional<std::chrono::system_clock::time_point> opt_timestamp;
    std::optional<std::filesystem::path> opt_path;
};

struct Task {
    [[= storm::primary]] int id{};
    [[= storm::fk<>]] Person assignee;
    [[= storm::fk<>]] Person reviewer;
    std::string description;
};

struct Course {
    [[= storm::primary]] int id{};
    std::string title;
};

// Auto junction table "student_courses" (#1071).
struct Student {
    [[= storm::primary]] int id{};
    std::string name;
    [[= storm::many_to_many<>]] std::vector<Course> courses;
};

struct Zone {
    [[= storm::primary]] int id{};
    std::string name;
};

// Composite key with a foreign key part.
struct Depot {
    [[= storm::primary_part]][[= storm::fk<>]] Zone zone;
    [[= storm::primary_part]] int number{};
};

struct Shipment {
    [[= storm::primary]] int id{};
    [[= storm::fk<>]] Depot depot;
    [[= storm::fk<>]] std::optional<Zone> destination;
};

struct Carrier {
    [[= storm::primary]] int id{};
};

// const targets: each references a table nothing else pulls forward.
struct Parcel {
    [[= storm::primary]] int id{};
    [[= storm::fk<>]] const Carrier carrier;
};

struct Cashier {
    [[= storm::primary]] int id{};
};

struct Receipt {
    [[= storm::primary]] int id{};
    [[= storm::fk<>]] std::optional<const Cashier> cashier;
};

} // namespace schema

// Composite indexes — must be outside namespace (specializing storm::Indexes)
template <> struct storm::Indexes<schema::Person> {
    using type = std::tuple<storm::Index<^^schema::Person::department, ^^schema::Person::age>,
                            storm::UniqueIndex<^^schema::Person::name, ^^schema::Person::department>>;
};
