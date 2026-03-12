find . -depth -name "*manager*" | while IFS= read -r file; do
    dir=$(dirname "$file")
    base=$(basename "$file")
    newbase=$(echo "$base" | sed 's/manager/master/g')
    echo mv "$file" "$dir/$newbase"   # 先测试，去掉 echo 再实际执行
done
