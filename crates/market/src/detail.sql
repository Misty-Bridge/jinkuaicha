|| jsonb_build_object('_profit_snapshot',p.premium_rate::text)
|| coalesce((SELECT jsonb_build_object('purchase_fee_rate',purchase_fee_rate,
 'redemption_fee_rate',redemption_fee_rate,'purchase_limit',purchase_limit,
 'purchase_status',coalesce(purchase_status,to_jsonb(p)->>'purchase_status'),'redeem_status',redeem_status)
 FROM fund_fee WHERE code=p.code),'{}'::jsonb)
|| coalesce((SELECT jsonb_build_object('holdings',holdings,'holding_quarter',quarter,'report_date',report_date)
 FROM fund_holdings WHERE code=p.code),'{"holdings":[],"holding_quarter":null,"report_date":null}'::jsonb)
