/*
Name of program: EECS 348 Assignment 8
Author: Rithvik Kondapalli
Description: Creates and makes five MySQL tables from CSV files and runs Assignment 7 queries
Inputs: Five CSV files and MySQL credentials from environment variables
Outputs: Query results and affected row counts
Original source: Aditya Kulkarni edited by ChatGPT
Collaborators: Aditya Kulkarni from the original code and ChatGPT modification
Creation/revision date: December 10, 2026
*/
#include <mysql_driver.h>
#include <mysql_connection.h>
#include <cppconn/statement.h>
#include <cppconn/resultset.h>
#include <cppconn/resultset_metadata.h>
#include <cppconn/exception.h>
// Standard libraries for output, memory management, files and data processing.
#include <iostream>
#include <iomanip>
#include <memory>
#include <string>
#include <vector>
#include <fstream>
#include <stdexcept>
#include <cstdlib>
#include <sstream>
#include <set>
#include <utility>

// stream query rows without keeping a second copy in a vector.
class TablePrinter {
public:
    // Print column headings, each row, and the total row count.
    void print(sql::ResultSet* res) const {
        if (!res) { std::cout << "(No result set)\n"; return; }
        // Read column metadata to determine the headings and column count.
        auto* meta = res->getMetaData();
        const unsigned int cols = meta->getColumnCount();
        for (unsigned int i = 1; i <= cols; ++i)
            std::cout << (i == 1 ? "" : "\t") << meta->getColumnLabel(i).c_str();
        std::cout << '\n';
        // Print each row as it is read, using NULL for missing values.
        size_t count = 0;
        while (res->next()) {
            for (unsigned int i = 1; i <= cols; ++i)
                std::cout << (i == 1 ? "" : "\t") << (res->isNull(i) ? "NULL" : res->getString(i).c_str());
            std::cout << '\n';
            ++count;
        }
        std::cout << "(" << count << " rows returned)\n\n";
    }
};

// Hide connection and statement handling behind a single public operation.
class MySQLFacade {
private:
    std::unique_ptr<sql::Connection> connection;
    TablePrinter printer;

    // Read credentials, check required values, connect and select the database.
    void connect() {
        const char* user = std::getenv("DB_USER");
        const char* pass = std::getenv("DB_PASS");
        const char* name = std::getenv("DB_NAME");
        if (!user || !pass) throw std::runtime_error("Set DB_USER and DB_PASS first.");
        auto* driver = sql::mysql::get_mysql_driver_instance();
        connection.reset(driver->connect("tcp://mysql.eecs.ku.edu:3306", user, pass));
        connection->setSchema(name ? name : user);
    }
public:
    // The only public operation: connect automatically and execute any SQL command.
    void sqlCommand(std::string command) {
        // Open the connection once and create a statement for this command.
        if (!connection) connect();
        std::unique_ptr<sql::Statement> statement(connection->createStatement());
        // Print returned rows for queries or the affected row count otherwise.
        if (statement->execute(command)) {
            std::unique_ptr<sql::ResultSet> result(statement->getResultSet());
            printer.print(result.get());
        } else {
            std::cout << "Rows affected: " << statement->getUpdateCount() << '\n';
        }
    }
};

// Read a CSV row, including quoted commas, escaped quotes and CRLF endings.
bool readCSV(std::istream& input, std::vector<std::string>& fields) {
    // Reset the row and track whether the current field is quoted.
    fields.clear();
    std::string field;
    bool quoted = false, readAny = false;
    char c;
    // Read characters until an unquoted row ending or end of file.
    while (input.get(c)) {
        readAny = true;
        // Handle doubled quotes, field separators and Windows line endings.
        if (c == '"') {
            if (quoted && input.peek() == '"') { input.get(c); field += '"'; }
            else quoted = !quoted;
        } else if (!quoted && c == ',') {
            fields.push_back(field); field.clear();
        } else if (!quoted && (c == '\n' || c == '\r')) {
            if (c == '\r' && input.peek() == '\n') input.get(c);
            fields.push_back(field); return true;
        } else field += c;
    }
    // Reject an unfinished quote and return the final row at EOF.
    if (quoted) throw std::runtime_error("Unclosed CSV quote");
    if (!readAny) return false;
    fields.push_back(field); return true;
}

// Remove whitespace surrounding CSV fields.
std::string trim(const std::string& value) {
    // Locate the first and last non-whitespace characters.
    const auto start = value.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    return value.substr(start, value.find_last_not_of(" \t\r\n") - start + 1);
}

// Convert the supplied month/day/year dates to MySQL format.
std::string mysqlDate(const std::string& value) {
    // Leave other date formats unchanged; parse slash-separated dates.
    if (value.find('/') == std::string::npos) return value;
    int month, day, year;
    char slash1, slash2;
    std::istringstream in(value);
    // Check the separators, numeric ranges and trailing characters.
    if (!(in >> month >> slash1 >> day >> slash2 >> year) ||
        slash1 != '/' || slash2 != '/' || month < 1 || month > 12 ||
        day < 1 || day > 31 || year < 1000 || year > 9999 ||
        in.peek() != std::char_traits<char>::eof())
        throw std::runtime_error("Invalid date: " + value);
    // reject dates outside the actual number of days in a month.
    const int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    if (day > days[month - 1] + (month == 2 && leap ? 1 : 0))
        throw std::runtime_error("Invalid date: " + value);
    // Format the validated date as YYYY-MM-DD.
    std::ostringstream out;
    out << year << '-' << std::setfill('0') << std::setw(2) << month
        << '-' << std::setw(2) << day;
    return out.str();
}

// Encode fields as MySQL hex string literals to avoid SQL quoting issues.
std::string sqlValue(const std::string& value) {
    // Convert missing values to SQL NULL and encode other values as hex.
    if (value == "NULL" || value.empty()) return "NULL";
    const char* digits = "0123456789ABCDEF";
    std::string hex = "CONVERT(X'";
    for (unsigned char c : value) {
        hex += digits[c >> 4]; hex += digits[c & 15];
    }
    return hex + "' USING utf8mb4)";
}

// Load rows using the CSV header, or schema order when no header is present.
std::string csvInsert(const std::string& table, const std::string& filename,
                      const std::vector<std::string>& columns) {
    // Open the file and read its first row, removing any UTF-8 BOM.
    std::ifstream input(filename);
    if (!input) throw std::runtime_error("Cannot open " + filename);
    std::vector<std::string> row, header = columns;
    if (!readCSV(input, row)) throw std::runtime_error("Empty CSV: " + filename);
    if (!row.empty() && row[0].compare(0, 3, "\xEF\xBB\xBF") == 0) row[0].erase(0, 3);
    for (auto& field : row) field = trim(field);
    // Detect a header and verify its column names and uniqueness.
    bool hasHeader = false;
    for (const auto& col : columns) if (row[0] == col) hasHeader = true;
    if (hasHeader) {
        header = row;
        if (header.size() != columns.size() || std::set<std::string>(header.begin(), header.end()).size() != columns.size())
            throw std::runtime_error("Invalid CSV header in " + filename);
        for (const auto& col : header) {
            bool valid = false;
            for (const auto& expected : columns) if (col == expected) valid = true;
            if (!valid) throw std::runtime_error("Invalid CSV header: " + col);
        }
    }
    // Build the INSERT prefix using the CSV column order.
    std::string command = "INSERT INTO " + table + " (";
    for (size_t i = 0; i < header.size(); ++i) command += (i ? "," : "") + header[i];
    command += ") VALUES ";
    bool first = true;
    // Trim each row, skip blank rows and check the field count.
    auto append = [&]() {
        for (auto& field : row) field = trim(field);
        if (row.size() == 1 && row[0].empty()) return;
        if (row.size() != header.size()) throw std::runtime_error("Wrong column count in " + filename);
        // Separate rows and convert each field to a SQL value.
        if (!first) command += ",";
        first = false;
        command += "(";
        for (size_t i = 0; i < row.size(); ++i) {
            if (i) command += ",";
            command += sqlValue(header[i] == "FacHireDate" ? mysqlDate(row[i]) : row[i]);
        }
        command += ")";
    };
    // Include the first row if it is data, then process remaining rows.
    if (!hasHeader) append();
    while (readCSV(input, row)) append();
    return first ? "" : command;
}

// Coordinate database setup and the twelve assignment queries.
class AssignmentApp {
private:
    MySQLFacade db;
    //share table-reset logic and release each insert buffer after use.
    void resetTable(const std::string& table, const std::string& schema, std::string insert) {
        // Remove the old table, recreate it and insert the CSV rows.
        db.sqlCommand("DROP TABLE IF EXISTS " + table);
        db.sqlCommand(schema);
        if (!insert.empty()) db.sqlCommand(std::move(insert));
    }
    void initializeDatabase() {
        // Validate all CSVs before any table is dropped.
        std::string insertCourse = csvInsert("Course", "course.csv", {"CourseNo", "CrsDesc", "CrsUnits"});
        std::string insertEnrollment = csvInsert("Enrollment", "enrollment.csv", {"OfferNo", "StdNo", "EnrGrade"});
        std::string insertFaculty = csvInsert("Faculty", "faculty.csv", {"FacNo", "FacFirstName", "FacLastName", "FacCity", "FacState", "FacDept", "FacRank", "FacSalary", "FacSupervisor", "FacHireDate", "FacZipCode"});
        std::string insertOffering = csvInsert("Offering", "offering.csv", {"OfferNo", "CourseNo", "OffTerm", "OffYear", "OffLocation", "OffTime", "FacNo", "OffDays"});
        std::string insertStudent = csvInsert("Student", "student.csv", {"StdNo", "StdFirstName", "StdLastName", "StdCity", "StdState", "StdZip", "StdMajor", "StdClass", "StdGPA"});
        // Recreate each table using the specified schema and prepared insert.
        resetTable("Course", "CREATE TABLE Course (CourseNo CHAR(6), CrsDesc VARCHAR(50), CrsUnits INTEGER, PRIMARY KEY (CourseNo))", std::move(insertCourse));
        resetTable("Enrollment", "CREATE TABLE Enrollment (OfferNo INTEGER, StdNo CHAR(11), EnrGrade DECIMAL(3,2), PRIMARY KEY (OfferNo, StdNo))", std::move(insertEnrollment));
        resetTable("Faculty", "CREATE TABLE Faculty (FacNo CHAR(11), FacFirstName VARCHAR(30), FacLastName VARCHAR(30), FacCity VARCHAR(30), FacState CHAR(2), FacDept CHAR(10), FacRank CHAR(4), FacSalary DECIMAL(10,2), FacSupervisor CHAR(11), FacHireDate DATE, FacZipCode CHAR(10), PRIMARY KEY (FacNo))", std::move(insertFaculty));
        resetTable("Offering", "CREATE TABLE Offering (OfferNo INTEGER, CourseNo CHAR(6), OffTerm CHAR(6), OffYear INTEGER, OffLocation VARCHAR(30), OffTime VARCHAR(10), FacNo CHAR(11), OffDays CHAR(6) DEFAULT 'MW', PRIMARY KEY (OfferNo))", std::move(insertOffering));
        resetTable("Student", "CREATE TABLE Student (StdNo CHAR(11), StdFirstName VARCHAR(50), StdLastName VARCHAR(50), StdCity VARCHAR(50), StdState CHAR(2), StdZip CHAR(10), StdMajor CHAR(6), StdClass CHAR(6), StdGPA DECIMAL(3,2) DEFAULT 0, PRIMARY KEY (StdNo))", std::move(insertStudent));
    }
    // Display the query number and SQL before executing it.
    void runSelectQuery(int number, const std::string& command) {
        std::cout << "\nQuery " << number << ":\nSQL: " << command << '\n';
        db.sqlCommand(command);
    }
    // Execute a modification and show the resulting Student table.
    void runModifyAndShowStudent(int number, const std::string& command) {
        runSelectQuery(number, command);
        db.sqlCommand("SELECT * FROM Student");
    }
    void runAllQueries() {

        // Query 1: Find students majoring in IS.
        runSelectQuery(1,
            "SELECT * FROM Student WHERE StdMajor = 'IS'");


        // Query 2: Find students enrolled in more than two courses.
        runSelectQuery(2,
            "SELECT StdNo FROM Enrollment GROUP BY StdNo HAVING COUNT(*) > 2");


        // Query 3: Find faculty hired in 2010 or earlier.
        runSelectQuery(3,
            "SELECT FacFirstName, FacLastName FROM Faculty WHERE YEAR(FacHireDate) <= 2010");


        // Query 4: Find course numbers offered in summer 2020.
        runSelectQuery(4,
            "SELECT CourseNo FROM Offering WHERE OffTerm = 'SUMMER' AND OffYear = 2020");


        // Query 5: Find faculty living in ZIP code 98114.
        runSelectQuery(5,
            "SELECT FacFirstName, FacLastName FROM Faculty WHERE FacZipCode LIKE '98114%'");


        // Query 6: Find the second-highest distinct GPA.
        runSelectQuery(6,
            "SELECT DISTINCT StdGPA FROM Student ORDER BY StdGPA DESC LIMIT 1 OFFSET 1");


        // Query 7: Find people who are both students and faculty.
        runSelectQuery(7,
            "SELECT s.StdFirstName, s.StdLastName "
            "FROM Student s INNER JOIN Faculty f ON s.StdNo = f.FacNo");


        // Query 8: Count enrollments for each student.
        runSelectQuery(8,
            "SELECT s.StdNo, s.StdFirstName, s.StdLastName, COUNT(e.OfferNo) AS NumCourses "
            "FROM Student s LEFT JOIN Enrollment e ON s.StdNo = e.StdNo "
            "GROUP BY s.StdNo, s.StdFirstName, s.StdLastName");


        // Query 9: Find the three highest-paid faculty members.
        runSelectQuery(9,
            "SELECT FacFirstName, FacLastName, FacSalary "
            "FROM Faculty ORDER BY FacSalary DESC LIMIT 3");


        // Query 10: Insert Alice Smith and display the updated table.
        runModifyAndShowStudent(10,
            "INSERT INTO Student (StdNo, StdFirstName, StdLastName, StdCity, StdState, StdZip, StdMajor, StdClass, StdGPA) "
            "VALUES ('888-88-8888', 'ALICE', 'SMITH', 'TOPEKA', 'KS', '66610-1234', 'CS', 'JR', 3.85)");


        // Query 11: Find students without enrollment records.
        runSelectQuery(11,
            "SELECT s.* FROM Student s "
            "LEFT JOIN Enrollment e ON s.StdNo = e.StdNo "
            "WHERE e.StdNo IS NULL");


        // Query 12: Update Bob Norbert and display the updated table.
        runModifyAndShowStudent(12,
            "UPDATE Student SET StdCity = 'OVERLAND PARK', StdState = 'KS', StdZip = '66210' "
            "WHERE StdFirstName = 'BOB' AND StdLastName = 'NORBERT'");
    }
public:
    // Initialize the tables before running the assignment queries.
    void run() {
        initializeDatabase();
        runAllQueries();
    }
};

// Start the application and report any exception as an error.
int main() {
    try {
        AssignmentApp app;
        app.run();
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << '\n';
        return 1;
    }
    return 0;
}
