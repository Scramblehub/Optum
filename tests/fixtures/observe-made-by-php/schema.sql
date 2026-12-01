CREATE TABLE customers (id INT PRIMARY KEY AUTO_INCREMENT, name VARCHAR(80) NOT NULL);
CREATE TABLE invoices (id INT PRIMARY KEY AUTO_INCREMENT, customer_id INT NOT NULL, total DECIMAL(10, 2) NOT NULL);
INSERT INTO customers (name) VALUES ('Test Customer A'), ('Test Customer B');
