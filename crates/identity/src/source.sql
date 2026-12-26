-- A single statement snapshot, projected fields only, no unverified credentials.
WITH identities AS (
SELECT jsonb_build_object(
 'id',u.id,'email',u.email,'nickname',coalesce(p.nickname,''),
 'role',p.role,'status',CASE WHEN u.banned_until>now() THEN 'banned' ELSE p.status END,
 'avatar_ref',nullif(p.avatar_url,''),'created_at',u.created_at,'last_login',u.last_sign_in_at,
 'fund_favorites',coalesce((SELECT jsonb_agg(jsonb_build_object('fund_code',f.fund_code,'added_at',f.added_at)
   ORDER BY f.fund_code) FROM public.fund_favorites f WHERE f.user_id=u.id),'[]'::jsonb),
 'user_watchlist','[]'::jsonb,
 'settings',(SELECT jsonb_build_object('dark_mode',s.dark_mode,'default_page',s.default_page,
   'page_size',s.page_size,'show_suspended',s.show_suspended,'columns_config',s.columns_config)
   FROM public.user_settings s WHERE s.user_id=u.id)
) AS profile, u.email_confirmed_at IS NOT NULL AS confirmed,
 CASE WHEN u.email_confirmed_at IS NOT NULL THEN u.encrypted_password END AS credential
FROM auth.users u JOIN public.profiles p ON p.id=u.id
WHERE u.deleted_at IS NULL AND lower(trim(p.email))=lower(trim(u.email))
ORDER BY u.id
)
SELECT jsonb_build_object(
 'users',(SELECT count(*) FROM auth.users),
 'profiles',(SELECT count(*) FROM public.profiles),
 'verified',(SELECT count(*) FROM auth.users WHERE email_confirmed_at IS NOT NULL),
 'favorites',(SELECT count(*) FROM public.fund_favorites),
 'owners',(SELECT count(DISTINCT user_id) FROM public.fund_favorites),
 'settings',(SELECT count(*) FROM public.user_settings),
 'mfa',(SELECT count(*) FROM auth.mfa_factors),
 'rows',(SELECT jsonb_agg(to_jsonb(i)) FROM identities i)
) AS bundle
