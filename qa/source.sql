CREATE EXTENSION pgcrypto;
CREATE SCHEMA auth;
CREATE TABLE auth.users (id uuid primary key, email text, email_confirmed_at timestamptz,
 encrypted_password text, banned_until timestamptz,created_at timestamptz,last_sign_in_at timestamptz,deleted_at timestamptz);
CREATE TABLE auth.mfa_factors (id uuid);
CREATE TABLE profiles (id uuid primary key,email text,nickname text,role text,status text,avatar_url text);
CREATE TABLE fund_favorites(user_id uuid,fund_code text,added_at timestamptz,primary key(user_id,fund_code));
CREATE TABLE user_settings(user_id uuid,dark_mode text,default_page text,page_size int,show_suspended boolean,columns_config jsonb);
