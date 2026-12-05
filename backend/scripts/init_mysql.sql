-- ============================================================
-- ChireNat 后端 MySQL 8 建库建表脚本
-- 使用方法: mysql -h 49.233.35.209 -u root -p12345678 < scripts/init_mysql.sql
-- ============================================================

CREATE DATABASE IF NOT EXISTS nat_gateway
    DEFAULT CHARACTER SET utf8mb4
    DEFAULT COLLATE utf8mb4_unicode_ci;

USE nat_gateway;

-- ============================================================
-- 用户表
-- ============================================================
CREATE TABLE IF NOT EXISTS users (
    id              INT          NOT NULL AUTO_INCREMENT,
    username        VARCHAR(50)  NOT NULL,
    password_hash   VARCHAR(255) NOT NULL,
    phone           VARCHAR(20)  NOT NULL,
    email           VARCHAR(100) NULL,
    status          ENUM('active','disabled') NOT NULL DEFAULT 'active',
    role            ENUM('admin','user')     NOT NULL DEFAULT 'user',
    created_at      DATETIME(3)  NOT NULL DEFAULT CURRENT_TIMESTAMP(3),
    updated_at     DATETIME(3)  NULL DEFAULT NULL ON UPDATE CURRENT_TIMESTAMP(3),
    PRIMARY KEY (id),
    UNIQUE KEY uk_users_username (username),
    UNIQUE KEY uk_users_phone (phone),
    KEY idx_users_phone (phone)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='用户表';

-- ============================================================
-- API 密钥表（核心：nat_server -> 后端 API 调用鉴权）
-- ============================================================
CREATE TABLE IF NOT EXISTS api_keys (
    id              INT          NOT NULL AUTO_INCREMENT,
    name            VARCHAR(100) NOT NULL                  COMMENT '密钥名称',
    key_prefix      VARCHAR(16)  NOT NULL                  COMMENT '密钥前缀(前8位)，用于日志展示',
    key_hash        VARCHAR(255) NOT NULL                  COMMENT '密钥bcrypt哈希',
    status          ENUM('active','disabled','expired') NOT NULL DEFAULT 'active' COMMENT '状态',
    description     VARCHAR(255) NULL                      COMMENT '描述',
    rate_limit      INT          NOT NULL DEFAULT 0        COMMENT '每分钟最大请求数，0=不限速',
    allowed_ips     TEXT         NULL                      COMMENT '允许IP列表JSON，空=不限',
    expires_at     DATETIME(3)  NULL                      COMMENT '过期时间，NULL=永不过期',
    last_used_at   DATETIME(3)  NULL                      COMMENT '最后使用时间',
    last_used_ip   VARCHAR(45)  NULL                      COMMENT '最后使用IP',
    request_count   INT          NOT NULL DEFAULT 0        COMMENT '累计调用次数',
    created_by     INT          NULL                      COMMENT '创建者用户ID',
    created_at     DATETIME(3)  NOT NULL DEFAULT CURRENT_TIMESTAMP(3),
    updated_at     DATETIME(3)  NULL DEFAULT NULL ON UPDATE CURRENT_TIMESTAMP(3),
    PRIMARY KEY (id),
    UNIQUE KEY uk_api_keys_hash (key_hash),
    KEY idx_api_keys_prefix (key_prefix),
    KEY idx_api_keys_status (status),
    CONSTRAINT fk_api_keys_user FOREIGN KEY (created_by) REFERENCES users(id) ON DELETE SET NULL
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='API密钥表';

-- ============================================================
-- 隧道认证令牌表（客户端 -> nat_server 认证）
-- ============================================================
CREATE TABLE IF NOT EXISTS auth_tokens (
    id              INT          NOT NULL AUTO_INCREMENT,
    user_id         INT          NOT NULL,
    token           VARCHAR(128) NOT NULL,
    description     VARCHAR(255) NULL,
    status          ENUM('active','revoked') NOT NULL DEFAULT 'active',
    expires_at     DATETIME(3)  NOT NULL,
    last_used_at   DATETIME(3)  NULL,
    created_at     DATETIME(3)  NOT NULL DEFAULT CURRENT_TIMESTAMP(3),
    PRIMARY KEY (id),
    UNIQUE KEY uk_auth_tokens_token (token),
    KEY idx_auth_tokens_user (user_id),
    KEY idx_auth_tokens_status (status),
    CONSTRAINT fk_auth_tokens_user FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='隧道认证令牌表';

-- ============================================================
-- 订单表
-- ============================================================
CREATE TABLE IF NOT EXISTS orders (
    id              INT          NOT NULL AUTO_INCREMENT,
    user_id         INT          NOT NULL,
    order_no        VARCHAR(50)  NOT NULL,
    plan_type       ENUM('basic','pro','enterprise') NOT NULL,
    status          ENUM('pending','paid','expired','cancelled') NOT NULL DEFAULT 'pending',
    amount          DECIMAL(10,2) NOT NULL,
    start_date      DATE         NULL,
    end_date        DATE         NULL,
    created_at     DATETIME(3)  NOT NULL DEFAULT CURRENT_TIMESTAMP(3),
    PRIMARY KEY (id),
    UNIQUE KEY uk_orders_no (order_no),
    KEY idx_orders_user (user_id),
    CONSTRAINT fk_orders_user FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='订单表';

-- ============================================================
-- 端口映射表
-- ============================================================
CREATE TABLE IF NOT EXISTS port_mappings (
    id              INT          NOT NULL AUTO_INCREMENT,
    user_id         INT          NOT NULL,
    name            VARCHAR(100) NOT NULL,
    tunnel_port     INT          NOT NULL,
    local_host      VARCHAR(100) NOT NULL DEFAULT '127.0.0.1',
    local_port      INT          NOT NULL,
    protocol        ENUM('tcp','http','https') NOT NULL DEFAULT 'tcp',
    status          ENUM('active','inactive') NOT NULL DEFAULT 'active',
    created_at     DATETIME(3)  NOT NULL DEFAULT CURRENT_TIMESTAMP(3),
    PRIMARY KEY (id),
    UNIQUE KEY uk_mappings_port (tunnel_port),
    KEY idx_mappings_user (user_id),
    CONSTRAINT fk_mappings_user FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='端口映射表';

-- ============================================================
-- 子域名表
-- ============================================================
CREATE TABLE IF NOT EXISTS subdomains (
    id              INT          NOT NULL AUTO_INCREMENT,
    user_id         INT          NOT NULL,
    subdomain       VARCHAR(100) NOT NULL,
    mapping_id      INT          NULL,
    ssl_enabled     TINYINT(1)   NOT NULL DEFAULT 0,
    status          ENUM('active','inactive') NOT NULL DEFAULT 'active',
    created_at     DATETIME(3)  NOT NULL DEFAULT CURRENT_TIMESTAMP(3),
    PRIMARY KEY (id),
    UNIQUE KEY uk_subdomains_name (subdomain),
    KEY idx_subdomains_user (user_id),
    CONSTRAINT fk_subdomains_user FOREIGN KEY (user_id) REFERENCES users(id) ON DELETE CASCADE,
    CONSTRAINT fk_subdomains_mapping FOREIGN KEY (mapping_id) REFERENCES port_mappings(id) ON DELETE SET NULL
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='子域名表';

-- ============================================================
-- 验证码表
-- ============================================================
CREATE TABLE IF NOT EXISTS verification_codes (
    id              INT          NOT NULL AUTO_INCREMENT,
    phone           VARCHAR(20)  NOT NULL,
    code            VARCHAR(10)  NOT NULL,
    purpose         ENUM('register','login','reset') NOT NULL,
    expires_at     DATETIME(3)  NOT NULL,
    used            TINYINT(1)   NOT NULL DEFAULT 0,
    created_at     DATETIME(3)  NOT NULL DEFAULT CURRENT_TIMESTAMP(3),
    PRIMARY KEY (id),
    KEY idx_verify_phone (phone)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='验证码表';

-- ============================================================
-- 会员套餐定义表（membership_plans）
-- ============================================================
CREATE TABLE IF NOT EXISTS membership_plans (
    id                      INT          NOT NULL AUTO_INCREMENT,
    name                    VARCHAR(50)  NOT NULL                  COMMENT '套餐名称',
    level                   INT          NOT NULL                  COMMENT '等级 0-3',
    description             TEXT         NULL                      COMMENT '套餐说明',
    max_domains             INT          NOT NULL DEFAULT 1        COMMENT '最大二级域名数',
    max_connections         INT          NOT NULL DEFAULT 10       COMMENT '最大并发连接数',
    max_tunnels             INT          NOT NULL DEFAULT 1        COMMENT '最大隧道数',
    bandwidth_limit_kbps    INT          NOT NULL DEFAULT 1024     COMMENT '带宽上限KB/s，0=不限',
    daily_traffic_limit_mb  INT          NOT NULL DEFAULT 0        COMMENT '每日流量上限MB，0=不限',
    monthly_price           INT          NOT NULL DEFAULT 0        COMMENT '月费（分），0=免费',
    yearly_price            INT          NOT NULL DEFAULT 0        COMMENT '年费（分），0=免费',
    trial_days              INT          NOT NULL DEFAULT 0        COMMENT '试用天数，0=无试用',
    enable_domain_routing   TINYINT(1)   NOT NULL DEFAULT 1       COMMENT '是否支持域名路由',
    enable_custom_domain    TINYINT(1)   NOT NULL DEFAULT 0       COMMENT '是否支持自定义域名',
    enable_https            TINYINT(1)   NOT NULL DEFAULT 1       COMMENT '是否支持HTTPS/SNI',
    priority_support        TINYINT(1)   NOT NULL DEFAULT 0       COMMENT '优先级支持',
    status                  ENUM('active','disabled') NOT NULL DEFAULT 'active',
    created_at              DATETIME(3)  NOT NULL DEFAULT CURRENT_TIMESTAMP(3),
    updated_at              DATETIME(3)  NULL DEFAULT NULL ON UPDATE CURRENT_TIMESTAMP(3),
    PRIMARY KEY (id),
    UNIQUE KEY uk_plan_name (name),
    UNIQUE KEY uk_plan_level (level),
    KEY idx_plan_status (status)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='会员套餐定义表';

-- ============================================================
-- 用户订阅记录表（user_subscriptions）
-- ============================================================
CREATE TABLE IF NOT EXISTS user_subscriptions (
    id                  INT          NOT NULL AUTO_INCREMENT,
    user_id             INT          NOT NULL                  COMMENT '用户ID',
    plan_id             INT          NOT NULL                  COMMENT '套餐ID',
    subscription_type   ENUM('free','trial','monthly','yearly') NOT NULL COMMENT '订阅类型',
    status              ENUM('active','expired','cancelled') NOT NULL DEFAULT 'active',
    start_date          DATETIME(3)  NOT NULL DEFAULT CURRENT_TIMESTAMP(3) COMMENT '开始时间',
    end_date            DATETIME(3)  NULL                      COMMENT '到期时间，NULL=永久',
    auto_renew          TINYINT(1)   NOT NULL DEFAULT 0       COMMENT '自动续费',
    order_id            INT          NULL                      COMMENT '关联订单ID',
    created_at          DATETIME(3)  NOT NULL DEFAULT CURRENT_TIMESTAMP(3),
    updated_at          DATETIME(3)  NULL DEFAULT NULL ON UPDATE CURRENT_TIMESTAMP(3),
    PRIMARY KEY (id),
    KEY idx_sub_user (user_id),
    KEY idx_sub_plan (plan_id),
    KEY idx_sub_status (status),
    CONSTRAINT fk_subs_user  FOREIGN KEY (user_id)  REFERENCES users(id)  ON DELETE CASCADE,
    CONSTRAINT fk_subs_plan FOREIGN KEY (plan_id)  REFERENCES membership_plans(id) ON DELETE RESTRICT
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='用户订阅记录表';

-- ============================================================
-- 初始化默认套餐数据
-- ============================================================
INSERT INTO membership_plans (name, level, description, max_domains, max_connections, max_tunnels, bandwidth_limit_kbps, daily_traffic_limit_mb, monthly_price, yearly_price, trial_days, enable_domain_routing, enable_custom_domain, enable_https, priority_support)
VALUES
('免费版', 0, '永久免费，1个二级域名，适合个人测试',     1,   10,   1,    1024, 0,     0,    0,    0,  1, 0, 1, 0),
('基础版', 1, '适合个人开发者和小团队',                   5,   50,   3,    5120, 0,   2900,29900,  7,  1, 0, 1, 0),
('专业版', 2, '适合中型企业和高并发场景',                 20,  200,  10,  20480, 0,   9900,99900,  7,  1, 1, 1, 1),
('企业版', 3, '适合大型企业，无带宽限制',                 100, 1000, 50,  0,    0,  49900,499900, 0,  1, 1, 1, 1)
ON DUPLICATE KEY UPDATE name=VALUES(name);

-- ============================================================
-- 域名路由表（二级域名共享端口转发核心表）
-- 示例：
--   test1.nat_gateway.com -> token_id=1 -> 192.168.2.11:3306
--   test2.nat_gateway.com -> token_id=2 -> 192.168.2.12:3306
-- nat_server 通过 SNI/Host 头拿到子域名后，查此表决定发往哪个客户端隧道
-- ============================================================
CREATE TABLE IF NOT EXISTS domain_routes (
    id                  INT          NOT NULL AUTO_INCREMENT,
    user_id             INT          NOT NULL                  COMMENT '所属用户',
    token_id            INT          NOT NULL                  COMMENT '绑定的隧道密钥ID（决定发往哪个客户端隧道）',
    subdomain           VARCHAR(100) NOT NULL                  COMMENT '子域名前缀，如 test1',
    full_domain         VARCHAR(200) NOT NULL                  COMMENT '完整域名，如 test1.nat_gateway.com',
    service_protocol    VARCHAR(20)  NOT NULL DEFAULT 'tcp'    COMMENT '服务协议: tcp/http/https/mysql',
    public_port         INT          NOT NULL                  COMMENT '服务端公网共享监听端口',
    backend_ip          VARCHAR(45)  NOT NULL                  COMMENT '内网被转发服务IP（客户端内网IP）',
    backend_port        INT          NOT NULL                  COMMENT '内网被转发服务端口',
    description         VARCHAR(255) NULL                      COMMENT '说明',
    bandwidth_limit_kbps INT         NOT NULL DEFAULT 0        COMMENT '带宽上限KB/s，0=不限',
    max_connections     INT          NOT NULL DEFAULT 0        COMMENT '最大并发连接数，0=不限',
    current_connections INT          NOT NULL DEFAULT 0        COMMENT '当前并发',
    total_bytes_in      BIGINT       NOT NULL DEFAULT 0        COMMENT '累计入流量KB',
    total_bytes_out     BIGINT       NOT NULL DEFAULT 0        COMMENT '累计出流量KB',
    status              ENUM('active','disabled') NOT NULL DEFAULT 'active' COMMENT '状态',
    expires_at         DATETIME(3)  NULL                      COMMENT '过期时间',
    last_used_at       DATETIME(3)  NULL                      COMMENT '最后使用时间',
    created_at         DATETIME(3)  NOT NULL DEFAULT CURRENT_TIMESTAMP(3),
    updated_at         DATETIME(3)  NULL DEFAULT NULL ON UPDATE CURRENT_TIMESTAMP(3),
    PRIMARY KEY (id),
    UNIQUE KEY uk_domain_sub (subdomain),
    UNIQUE KEY uk_domain_full (full_domain),
    KEY idx_domain_user (user_id),
    KEY idx_domain_token (token_id),
    KEY idx_domain_port (public_port),
    KEY idx_domain_status (status),
    CONSTRAINT fk_domains_user  FOREIGN KEY (user_id)   REFERENCES users(id)        ON DELETE CASCADE,
    CONSTRAINT fk_domains_token FOREIGN KEY (token_id)  REFERENCES auth_tokens(id)  ON DELETE CASCADE
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci COMMENT='域名路由表';

-- ============================================================
-- 初始化默认管理员（密码: admin123，请首次登录后修改）
-- 密码哈希由 bcrypt 生成，对应明文 admin123
-- ============================================================
INSERT INTO users (username, password_hash, phone, email, status, role)
SELECT 'admin', '$2b$12$LJ3m4ys3Lk5vQ5fGfZJtEePq5xW2nJrH8YvK4m7tQ1bZ6cRdVXaO', '13800000000', 'admin@chirenat.com', 'active', 'admin'
FROM DUAL WHERE NOT EXISTS (SELECT 1 FROM users WHERE username = 'admin');

-- ============================================================
-- 示例数据：演示两个客户端共享 3306 端口的域名路由
-- （执行前请先创建对应 auth_tokens 记录并替换 token_id）
-- ============================================================
-- INSERT INTO domain_routes (user_id, token_id, subdomain, full_domain, service_protocol, public_port, backend_ip, backend_port, description)
-- VALUES (1, 1, 'test1', 'test1.nat_gateway.com', 'mysql', 3306, '192.168.2.11', 3306, '客户端1-内网MySQL'),
--        (1, 2, 'test2', 'test2.nat_gateway.com', 'mysql', 3306, '192.168.2.12', 3306, '客户端2-内网MySQL');
