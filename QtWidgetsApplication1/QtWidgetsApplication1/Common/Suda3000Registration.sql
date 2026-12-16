-- @business is the newly restored database; @suda5000 selects the 5000 picker contract. Run from master on its own connection.
SET NOCOUNT ON;
SET XACT_ABORT ON;
DECLARE @edition varchar(16) = 'unknown', @control sysname, @account sysname,
        @company nvarchar(4000), @problem nvarchar(4000), @locked int = -1,
        @resource nvarchar(255), @registered bit = 0;
BEGIN TRY
    DECLARE @businessExec nvarchar(300) = QUOTENAME(@business) + N'.sys.sp_executesql';
    DECLARE @standard bit, @pro bit;
    EXEC @businessExec N'
        DECLARE @required TABLE (edition char(1), tbl sysname, col sysname);
        INSERT @required VALUES
            (''S'',''am_sysparam'',''name''),(''S'',''am_sysparam'',''datavalue''),
            (''S'',''al_subject'',''subjectid''),(''S'',''al_subject'',''subcode''),
            (''S'',''aa_cred'',''credid''),(''S'',''aa_cred'',''credyearmonth''),(''S'',''aa_cred'',''billdate''),
            (''S'',''aa_creditem'',''credid''),(''S'',''aa_creditem'',''subjectid''),
            (''S'',''aa_creditem'',''debit''),(''S'',''aa_creditem'',''credit''),
            (''P'',''accoptions'',''optionname''),(''P'',''accoptions'',''optionvalue''),
            (''P'',''accinfo'',''startdate''),(''P'',''subject'',''subid''),
            (''P'',''credence'',''credid''),(''P'',''credence'',''postflag''),
            (''P'',''creditem'',''credid''),(''P'',''creditem'',''subid''),
            (''P'',''creditem'',''debit''),(''P'',''creditem'',''credit''),
            (''P'',''balance'',''yearmon''),(''P'',''balance'',''subid''),
            (''P'',''balance'',''bdebit''),(''P'',''balance'',''bcredit'');
        SELECT @s=MIN(CASE WHEN r.edition=''S'' AND c.column_id IS NULL THEN 0 ELSE 1 END),
               @p=MIN(CASE WHEN r.edition=''P'' AND c.column_id IS NULL THEN 0 ELSE 1 END)
        FROM @required r
        LEFT JOIN sys.tables t ON t.schema_id=SCHEMA_ID(''dbo'') AND LOWER(t.name)=r.tbl
        LEFT JOIN sys.columns c ON c.object_id=t.object_id AND LOWER(c.name)=r.col;',
        N'@s bit OUTPUT,@p bit OUTPUT', @standard OUTPUT,@pro OUTPUT;
    IF @standard=1 AND @pro=1 BEGIN
        SET @edition='ambiguous';
        RAISERROR(N'标准版和专业版业务表及关键列同时匹配，已暂停登记。',16,1);
    END;
    IF @standard=0 AND @pro=0
        RAISERROR(N'未发现完整的标准版或专业版业务表及关键列，已暂停登记。',16,1);
    IF @suda5000=1 AND @standard<>1
        RAISERROR(N'业务表不符合速达 5000 导账结构，已暂停登记。',16,1);
    SET @edition=CASE WHEN @suda5000=1 THEN '5000' WHEN @standard=1 THEN 'standard' ELSE 'pro' END;
    DECLARE @split int=CHARINDEX(N'_',@business);
    IF @split<2 OR @split>=LEN(@business) OR CHARINDEX(N',',@business)>0 OR @split+8>128
        RAISERROR(N'控制库登记需要“前缀_账套标识”格式的业务库名，且名称不能包含逗号。',16,1);
    DECLARE @prefix sysname=LEFT(@business,@split-1);
    SET @account=SUBSTRING(@business,@split+1,128);
    DECLARE @canonical sysname=@prefix+CASE WHEN @standard=1 AND @suda5000=0 THEN '_CWACCSET' ELSE '_SDAccset' END,
            @alternate sysname=@prefix+CASE WHEN @standard=1 AND @suda5000=0 THEN '_SDAccset' ELSE '_CWACCSET' END;
    IF @business IN (@canonical,@alternate)
        RAISERROR(N'业务库名占用了控制库名，已暂停登记。',16,1);
    DECLARE @companySql nvarchar(500)=CASE WHEN @standard=1
        THEN N'SELECT @n=MAX(CONVERT(nvarchar(4000),datavalue)) FROM dbo.am_sysparam WHERE name=N''CompanyName'''
        ELSE N'SELECT @n=MAX(CONVERT(nvarchar(4000),optionvalue)) FROM dbo.accoptions WHERE optionname=N''COMPANYNAME''' END;
    EXEC @businessExec @companySql,N'@n nvarchar(4000) OUTPUT',@company OUTPUT;
    SET @company=COALESCE(NULLIF(LTRIM(RTRIM(@company)),N''),@account);

    -- Both suffixes occur in the field. Inspect existing controls before creating one.
    SET @resource=N'Suda3000:'+UPPER(@prefix);
    EXEC @locked=sys.sp_getapplock @Resource=@resource,@LockMode='Exclusive',@LockOwner='Session',@LockTimeout=15000;
    IF @locked<0 RAISERROR(N'未取得控制库登记锁。',16,1);
    DECLARE @candidate sysname=@canonical, @exec nvarchar(300), @matches bit, @i int=0;
    -- 5000 only discovers SDAccset; never reuse a CWACCSET control.
    WHILE @i<CASE WHEN @suda5000=1 THEN 1 ELSE 2 END BEGIN
        IF DB_ID(@candidate) IS NOT NULL BEGIN
            SET @exec=QUOTENAME(@candidate)+N'.sys.sp_executesql';
            EXEC @exec N'SELECT @ok=CASE WHEN OBJECT_ID(N''dbo.ACCSET'',N''U'') IS NOT NULL
                AND COL_LENGTH(N''dbo.ACCSET'',N''CORPNAME'') IS NOT NULL AND
                ((@std=1 AND COL_LENGTH(N''dbo.ACCSET'',N''NAME'') IS NOT NULL AND COL_LENGTH(N''dbo.ACCSET'',N''ACCSETNAME'') IS NULL)
                OR (@std=0 AND COL_LENGTH(N''dbo.ACCSET'',N''ACCSETNAME'') IS NOT NULL))
                THEN 1 ELSE 0 END',N'@std bit,@ok bit OUTPUT',@standard,@matches OUTPUT;
            IF @matches=1 BEGIN
                IF @control IS NOT NULL RAISERROR(N'同一前缀存在两个结构匹配的控制库，已暂停登记。',16,1);
                SET @control=@candidate;
            END;
        END;
        SET @candidate=@alternate;
        SET @i=@i+1;
    END;
    DECLARE @new bit=0, @sql nvarchar(max);
    IF @control IS NULL BEGIN
        IF DB_ID(@canonical) IS NOT NULL RAISERROR(N'目标控制库已存在但表结构不匹配，已暂停登记。',16,1);
        SET @control=@canonical;
        SET @sql=N'CREATE DATABASE '+QUOTENAME(@control);
        EXEC sys.sp_executesql @sql;
        SET @new=1;
    END;
    SET @exec=QUOTENAME(@control)+N'.sys.sp_executesql';
    BEGIN TRANSACTION;
    IF @new=1 BEGIN
        SET @sql=CASE WHEN @standard=1 THEN
            N'CREATE TABLE dbo.ACCSET ([NAME] sysname PRIMARY KEY,CORPNAME nvarchar(4000) NOT NULL)'
            ELSE N'CREATE TABLE dbo.ACCSET (ACCSETNAME sysname PRIMARY KEY,[NAME] sysname NOT NULL,CORPNAME nvarchar(4000) NOT NULL)' END;
        EXEC @exec @sql;
    END;
    DECLARE @key sysname=CASE WHEN @standard=1 THEN N'NAME' ELSE N'ACCSETNAME' END, @extraName bit;
    EXEC @exec N'SELECT @extra=CASE WHEN COL_LENGTH(N''dbo.ACCSET'',N''NAME'') IS NOT NULL AND
        COLUMNPROPERTY(OBJECT_ID(N''dbo.ACCSET''),N''NAME'',''IsComputed'')=0 AND
        COLUMNPROPERTY(OBJECT_ID(N''dbo.ACCSET''),N''NAME'',''IsIdentity'')=0 THEN 1 ELSE 0 END',
        N'@extra bit OUTPUT',@extraName OUTPUT;
    SET @sql=N'IF NOT EXISTS(SELECT 1 FROM dbo.ACCSET WITH (UPDLOCK,HOLDLOCK) WHERE '+QUOTENAME(@key)+N'=@id)
        INSERT dbo.ACCSET ('+QUOTENAME(@key)+N',CORPNAME'+CASE WHEN @standard=0 AND @extraName=1 THEN N',[NAME]' ELSE N'' END
        +N') VALUES(@id,@name'+CASE WHEN @standard=0 AND @extraName=1 THEN N',@id' ELSE N'' END+N');
        IF (SELECT COUNT(*) FROM dbo.ACCSET WHERE '+QUOTENAME(@key)+N'=@id)<>1 OR NOT EXISTS
           (SELECT 1 FROM dbo.ACCSET WHERE '+QUOTENAME(@key)+N'=@id AND CORPNAME=@name)
           RAISERROR(N''控制表回读失败，账套标识重复或公司名称冲突。'',16,1);';
    EXEC @exec @sql,N'@id sysname,@name nvarchar(4000)',@account,@company;
    COMMIT TRANSACTION;
    SET @registered=1;
END TRY
BEGIN CATCH
    IF XACT_STATE()<>0 ROLLBACK TRANSACTION;
    SET @problem=ERROR_MESSAGE();
END CATCH;
IF @locked>=0 EXEC sys.sp_releaseapplock @Resource=@resource,@LockOwner='Session';
SELECT @edition AS edition,@control AS controlDatabase,@account AS accountKey,@company AS company,
       @registered AS registered,@problem AS problem;
